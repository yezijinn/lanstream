// ether_stream/common/udp_socket.h
// 用途：UDP 推流的 Winsock 封装（发送/接收套接字），与 ETHER/Npcap 路径完全解耦。
// 入口：sender.cpp 用 UdpSender；receiver.cpp 用 UdpReceiver。
// 依赖：winsock2/ws2tcpip/errors.h；不加载 Npcap，不需管理员权限。
// 错误：所有 Winsock 调用失败均输出 WSA 码 + 系统含义 + 对象 + 下一步，热路径 2s 限频。
#pragma once
#include <algorithm>

#ifndef ETHER_STREAM_UDP_SOCKET_H
#define ETHER_STREAM_UDP_SOCKET_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include <cstddef>
#include <cstdint>
#include <string>

#include "..\common\errors.h"

namespace ether_stream {

// UDP 发送端：可选绑定指定网卡 IPv4，关闭 ICMP 不可达导致的 WSAECONNRESET，
// 发送缓冲 4MB。未绑定时由 OS 路由选择出接口。
class UdpSender {
public:
    bool open(const std::string& bindIp, unsigned interfaceIndex, const char* configPath,
              const std::string& adapterGuid) {
        sock_ = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (sock_ == INVALID_SOCKET) {
            es::err::winsock("socket(UDP发送)", WSAGetLastError(),
                             "确认 Winsock 正常（WSAStartup 成功）；必要时重启电脑后重试。");
            return false;
        }
        // Windows 默认 UDP connect 后收到 ICMP 端口不可达会让后续 sendto 返回 WSAECONNRESET(10054)，
        // 必须关闭该行为。旧 SDK 头文件未导出 SIO_UDP_CONNRESET，用数值 0x9800000C 兜底。
#ifndef SIO_UDP_CONNRESET
#define ES_SIO_UDP_CONNRESET 0x9800000CL
#else
#define ES_SIO_UDP_CONNRESET SIO_UDP_CONNRESET
#endif
        BOOL connreset = FALSE;
        DWORD bytesReturned = 0;
        // SIO_UDP_CONNRESET 是 IOCTL，必须用 WSAIoctl；用 setsockopt 会返回 WSAENOPROTOOPT(10022)。
        if (::WSAIoctl(sock_, ES_SIO_UDP_CONNRESET, &connreset, sizeof(connreset),
                       nullptr, 0, &bytesReturned, nullptr, nullptr) == SOCKET_ERROR) {
            const int wsa = WSAGetLastError();
            es::err::log("[警告] 对象=WSAIoctl(SIO_UDP_CONNRESET) WSA错误=%d(0x%08lX) 系统含义=%s。"
                         "下一步：部分系统不支持此 IOCTL 通常可忽略；"
                         "若对端退出后频繁出现 WSAECONNRESET(10054) 再排查防火墙。",
                         wsa, static_cast<unsigned long>(static_cast<unsigned>(wsa)),
                         es::err::win32Reason(static_cast<DWORD>(wsa)).c_str());
        }
        int sndbuf = 4 * 1024 * 1024;
        if (::setsockopt(sock_, SOL_SOCKET, SO_SNDBUF,
                         reinterpret_cast<const char*>(&sndbuf),
                         sizeof(sndbuf)) != 0) {
            es::err::winsock("setsockopt(SO_SNDBUF=4MB)", WSAGetLastError(),
                             "可继续发送；若吞吐偏低请检查系统socket缓冲上限。");
        }
        if (!bindIp.empty()) {
            // IP_UNICAST_IF uses a network-order interface index. Binding only
            // the address can leave the outbound adapter choice to routing metrics.
            const unsigned networkIndex = ::htonl(interfaceIndex);
            if (::setsockopt(sock_, IPPROTO_IP, IP_UNICAST_IF,
                             reinterpret_cast<const char*>(&networkIndex),
                             sizeof(networkIndex)) != 0) {
                es::err::winsock("指定 UDP 发射网卡", WSAGetLastError(),
                    "检查所选网卡是否仍在线；在设置页重选网卡，或使用自动选卡。");
                close();
                return false;
            }
            sockaddr_in local{};
            local.sin_family = AF_INET;
            local.sin_port = 0;  // 临时端口，接收端按源地址回包不需要固定源端口
            if (::inet_pton(AF_INET, bindIp.c_str(), &local.sin_addr) != 1) {
                es::err::config(configPath ? configPath : "config.ini", "Sender",
                                "adapter_guid", adapterGuid.c_str(),
                                "对应网卡须有合法 IPv4 地址",
                                "在设置页重选网卡，或使用自动选卡。");
                close();
                return false;
            }
            if (::bind(sock_, reinterpret_cast<const sockaddr*>(&local),
                       sizeof(local)) != 0) {
                es::err::winsock("bind(UDP发送本地网卡)", WSAGetLastError(),
                                 "确认 adapter_guid 对应的网卡已启用且 IP 未变；"
                                 "或清空 adapter_guid 让 OS 自动选路。");
                close();
                return false;
            }
            std::printf("[信息] UDP 发送绑定本地网卡 IPv4=%s\n", bindIp.c_str());
        } else {
            std::printf("[信息] UDP 发送由 OS 路由自动选择出接口。\n");
        }
        return true;
    }

    // Bind a single unicast destination for the lifetime of this stream.
    // UDP connect sets the default peer locally. It does not confirm receipt.
    bool fixPeer(const std::string& ip, uint16_t port) {
        if (sock_ == INVALID_SOCKET || !port) return false;
        if (fixedPort_) return port == fixedPort_ && ip == cachedIp_;
        sockaddr_in peer{};
        peer.sin_family = AF_INET;
        peer.sin_port = ::htons(port);
        if (::inet_pton(AF_INET, ip.c_str(), &peer.sin_addr) != 1) return false;
        const auto address = ::ntohl(peer.sin_addr.s_addr);
        if (!address || address >= 0xe0000000u) return false;
        if (::connect(sock_, reinterpret_cast<const sockaddr*>(&peer), sizeof(peer)) != 0)
            return false;
        remote_ = peer;
        cachedIp_ = ip;
        fixedPort_ = port;
        return true;
    }

    bool setSegmentationSize(DWORD size) {
        if (sock_ == INVALID_SOCKET ||
            ::setsockopt(sock_, IPPROTO_UDP, UDP_SEND_MSG_SIZE,
                         reinterpret_cast<const char*>(&size), sizeof(size)) != 0)
            return false;
        segmentBytes_ = size;
        return true;
    }

    // Connected unicast only. The synchronous call borrows the input buffers.
    // Retry individual packets only when the whole batch was rejected.
    bool sendVectors(WSABUF* parts, DWORD count, size_t bytes, bool& rejected) noexcept {
        rejected = false;
        if (!fixedPort_ || !segmentBytes_ || !parts || count < 4 || count > 16 ||
            count % 2 || bytes > 65507) return false;
        size_t remaining = bytes;
        for (DWORD i = 0; i < count; i += 2) {
            const size_t expected = (std::min)(remaining, static_cast<size_t>(segmentBytes_));
            if (!parts[i].buf || !parts[i+1].buf || parts[i].len == 0 ||
                parts[i].len >= expected || parts[i+1].len != expected - parts[i].len)
                return false;
            remaining -= expected;
        }
        if (remaining) return false;
        DWORD sent = 0;
        if (::WSASend(sock_, parts, count, &sent, 0, nullptr, nullptr) == 0)
            return static_cast<size_t>(sent) == bytes;
        const int error = ::WSAGetLastError();
        rejected = error == WSAEINVAL || error == WSAEOPNOTSUPP || error == WSAEMSGSIZE;
        return false;
    }

    bool sendTo(const std::string& ip, uint16_t port,
                const unsigned char* data, size_t len,
                es::err::RateState& rate, unsigned char* header=nullptr, size_t headerBytes=0,
                bool* rejectedBatch=nullptr) {
        if (rejectedBatch) *rejectedBatch=false;
        if (sock_ == INVALID_SOCKET || !data || len == 0) return false;
        if (len > 65507u) {
            es::err::logRate(rate,
                "[错误] UDP 数据报长度=%lu 超过 IPv4 上限 65507，已丢弃。"
                "下一步：减小 [Sender] max_payload 或 crop。",
                static_cast<unsigned long>(len));
            return false;
        }
        // 目标 IP 在分片热路径中固定不变：命中缓存后无需重复 inet_pton。
        if (fixedPort_) {
            if (port != fixedPort_ || ip != cachedIp_) return false;
        } else if (ip != cachedIp_ || remote_.sin_addr.S_un.S_addr == 0) {
            sockaddr_in parsed{};
            parsed.sin_family = AF_INET;
            if (::inet_pton(AF_INET, ip.c_str(), &parsed.sin_addr) != 1) {
                es::err::logRate(rate,
                    "[错误] 对象=target_ip 当前值=%s 原因=不是合法 IPv4。"
                    "下一步：回控制面板【1 配置向导】重填对端 IP。", ip.c_str());
                return false;
            }
            remote_ = parsed;
            cachedIp_ = ip;
        }
        if (!fixedPort_) remote_.sin_port = ::htons(port);
        int rc;
        if (header && headerBytes && headerBytes<len) {
            WSABUF parts[2] = {{static_cast<ULONG>(headerBytes),reinterpret_cast<char*>(header)},
                {static_cast<ULONG>(len-headerBytes),reinterpret_cast<char*>(const_cast<unsigned char*>(data))}};
            DWORD sent=0;
            const int result = fixedPort_ ? ::WSASend(sock_,parts,2,&sent,0,nullptr,nullptr)
                : ::WSASendTo(sock_,parts,2,&sent,0,reinterpret_cast<const sockaddr*>(&remote_),
                              sizeof(remote_),nullptr,nullptr);
            rc = result == 0 ? static_cast<int>(sent) : SOCKET_ERROR;
        } else if (fixedPort_) {
            rc=::send(sock_,reinterpret_cast<const char*>(data),static_cast<int>(len),0);
        } else {
            rc=::sendto(sock_,reinterpret_cast<const char*>(data),static_cast<int>(len),0,
                        reinterpret_cast<const sockaddr*>(&remote_),sizeof(remote_));
        }
        if (rc != static_cast<int>(len)) {
            int wsa = WSAGetLastError();
            if (rc==SOCKET_ERROR && rejectedBatch &&
                    (wsa==WSAEMSGSIZE || wsa==WSAEINVAL || wsa==WSAEOPNOTSUPP)) {
                *rejectedBatch=true;
                return false;
            }
            es::err::logRate(rate,
                "[错误] 对象=UDP sendto 目标=%s:%u 长度=%lu WSA错误=%d(0x%08lX) 系统含义=%s。"
                "下一步：确认对端防火墙放行 UDP/%u、端口未被占用；"
                "若10054请确认对端接收端已启动；若10040请减小 max_payload。",
                ip.c_str(), static_cast<unsigned>(port),
                static_cast<unsigned long>(len), wsa,
                static_cast<unsigned long>(static_cast<unsigned>(wsa)),
                es::err::win32Reason(static_cast<DWORD>(wsa)).c_str(),
                static_cast<unsigned>(port));
            return false;
        }
        return true;
    }

    void close() {
        if (sock_ != INVALID_SOCKET) {
            ::closesocket(sock_);
            sock_ = INVALID_SOCKET;
        }
        fixedPort_ = 0;
        segmentBytes_ = 0;
    }
    ~UdpSender() { close(); }
    UdpSender() = default;
    UdpSender(const UdpSender&) = delete;
    UdpSender& operator=(const UdpSender&) = delete;

private:
    SOCKET sock_ = INVALID_SOCKET;
    uint16_t fixedPort_ = 0;
    DWORD segmentBytes_ = 0;
    sockaddr_in remote_{};        // 缓存目标地址，避免热路径重复 inet_pton
    std::string cachedIp_;        // 缓存对应的 IP 字符串，变更时重新解析
};

// UDP 接收端：绑定 listen_port，SO_RCVBUF 4MB，200ms 收包超时。
// 超时用于让 g_stop 检查及时生效（Ctrl+C ≤1s），不是忙等。
class UdpReceiver {
public:
    bool open(uint16_t port, const char* configPath) {
        sock_ = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (sock_ == INVALID_SOCKET) {
            es::err::winsock("socket(UDP接收)", WSAGetLastError(),
                             "确认 Winsock 正常；必要时重启电脑后重试。");
            return false;
        }
        // Windows 上 SO_REUSEADDR 允许两个接收端绑同一端口，导致“谁收到帧”不确定。
        // 改用 SO_EXCLUSIVEADDRUSE：独占绑定，重复绑定明确失败（WSA 10013/10048）。
        // UDP 无 TIME_WAIT，正常重启不会失败；失败时下方 bind 错误含 WSA 码 + 下一步。
        BOOL exclusive = TRUE;
        if (::setsockopt(sock_, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                         reinterpret_cast<const char*>(&exclusive),
                         sizeof(exclusive)) != 0) {
            es::err::winsock("setsockopt(SO_EXCLUSIVEADDRUSE)", WSAGetLastError(),
                             "忽略可继续；但可能允许其他接收端同时绑定同端口。");
        }
        int rcvbuf = 4 * 1024 * 1024;
        if (::setsockopt(sock_, SOL_SOCKET, SO_RCVBUF,
                         reinterpret_cast<const char*>(&rcvbuf),
                         sizeof(rcvbuf)) != 0) {
            es::err::winsock("setsockopt(SO_RCVBUF=4MB)", WSAGetLastError(),
                             "忽略可继续；若高帧率丢包请检查系统socket缓冲上限。");
        }
        sockaddr_in local{};
        local.sin_family = AF_INET;
        local.sin_port = ::htons(port);
        local.sin_addr.s_addr = htonl(INADDR_ANY);  // WiFi/网线/回环均可接收
        if (::bind(sock_, reinterpret_cast<const sockaddr*>(&local),
                   sizeof(local)) != 0) {
            int wsa = WSAGetLastError();
            char obj[128] = {};
            std::snprintf(obj, sizeof(obj), "bind(UDP接收:端口 %u 占用?)",
                          static_cast<unsigned>(port));
            std::string next = "确认没有另一个接收端占用该端口（可在 PowerShell 运行 "
                               "Get-NetUDPEndpoint -LocalPort 检查）；或修改 ";
            next += (configPath && *configPath) ? configPath : "config.ini";
            next += " [Receiver] listen_port 后重启两端。";
            es::err::winsock(obj, wsa, next.c_str());
            close();
            return false;
        }
        DWORD timeout = 200;  // 毫秒
        if (::setsockopt(sock_, SOL_SOCKET, SO_RCVTIMEO,
                         reinterpret_cast<const char*>(&timeout),
                         sizeof(timeout)) != 0) {
            es::err::winsock("setsockopt(SO_RCVTIMEO=200ms)", WSAGetLastError(),
                             "忽略可继续；但退出响应可能变慢。");
        }
        std::printf("[信息] UDP 接收端口=%u 已绑定（SO_RCVBUF=4MB，SO_EXCLUSIVEADDRUSE，收包超时200ms）。\n",
                    static_cast<unsigned>(port));
        return true;
    }

    // 返回实际收到字节数=收到数据，0=超时，-1=错误（非超时 WSA 错误已限频记录，2s 一次）。
    int recv(unsigned char* buf, size_t cap, uint32_t* fromIp = nullptr,
             uint16_t* fromPort = nullptr) {
        sockaddr_in from{};
        int fromLen = sizeof(from);
        int n = ::recvfrom(sock_, reinterpret_cast<char*>(buf),
                           static_cast<int>(cap), 0,
                           reinterpret_cast<sockaddr*>(&from), &fromLen);
        if (n > 0) {
            if (fromIp) *fromIp = ntohl(from.sin_addr.s_addr);
            if (fromPort) *fromPort = ntohs(from.sin_port);
            return n;
        }
        if (n == 0) return 0;
        int wsa = WSAGetLastError();
        if (wsa == WSAETIMEDOUT) return 0;
        // 热路径：非超时 WSA 错误在 recv() 中限频输出，避免持续错误时日志无界增长。
        es::err::logRate(recvErrRate_,
            "[错误] 对象=recvfrom(UDP接收) WSA错误=%d(0x%08lX) 系统含义=%s。"
            "下一步：检查防火墙/网卡状态；若持续失败请重启接收端。",
            wsa,
            static_cast<unsigned long>(static_cast<unsigned>(wsa)),
            es::err::win32Reason(static_cast<DWORD>(wsa)).c_str());
        return -1;
    }

    void close() {
        if (sock_ != INVALID_SOCKET) {
            ::closesocket(sock_);
            sock_ = INVALID_SOCKET;
        }
    }
    ~UdpReceiver() { close(); }
    UdpReceiver() = default;
    UdpReceiver(const UdpReceiver&) = delete;
    UdpReceiver& operator=(const UdpReceiver&) = delete;

private:
    SOCKET sock_ = INVALID_SOCKET;
    es::err::RateState recvErrRate_;  // recvfrom 非超时错误的限频状态（热路径 2s 一次）
};

}  // namespace ether_stream

#endif // ETHER_STREAM_UDP_SOCKET_H

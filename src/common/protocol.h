// ether_stream/common/protocol.h
// 2.5G 直连 · 原始以太网帧推流协议（发送端/接收端共用）
// 契约日期：2026-12-01。任何字段改动必须同步两端并更新协议版本。

#pragma once

#include <cstdint>
#include <cstddef>

namespace ether_stream {

// ---------------------------------------------------------------------------
// 1. 链路层
// ---------------------------------------------------------------------------
// 0x88B5 / 0x88B6 是 IEEE 保留的本地实验 EtherType，不会与常规协议冲突。
// 线上按大端存放，因此代码里用 htons(kEtherType)。
constexpr uint16_t kEtherType = 0x88B5;

// 自定义帧头之后 payload 的最大字节数。
// 默认 1400：以太网头 14B + 帧头 20B + 1400B = 1434B < 1500B，
// 即使对端网卡保持标准 MTU 也不会被丢弃。
// 两台 2.5G 网卡都开启 9KB 巨型帧时可提高到 8000 以上以减少分片数。
constexpr uint32_t kDefaultMaxPayload = 1400;

// ---------------------------------------------------------------------------
// 1b. 传输协议（配置值，缺省 ETHER 保证旧 config 行为不变）
// ---------------------------------------------------------------------------
// Sender.protocol:   ether | udp      （缺省 ether）
// Receiver.protocol: auto | ether | udp（缺省 ether）
// UDP 复用上面的 20B FrameHeader 分片，不依赖 Npcap / 管理员。
constexpr const char* kProtocolEther = "ether";
constexpr const char* kProtocolUdp   = "udp";
constexpr const char* kProtocolAuto  = "auto";

// UDP 目标端口 / 接收端监听端口。
// 建议 UDP 模式 max_payload=1200，保证 1200+20(帧头)+8(UDP)+20(IP)=1248 < 1500 MTU。
constexpr uint16_t kDefaultPort = 4456;

// ---------------------------------------------------------------------------
// 2. 分片帧头（20 字节，主机字节序；跨机器同架构 x64 无需转换）
// ---------------------------------------------------------------------------
//  0..3   magic          = kFrameMagic
//  4..7   frame_seq      单调递增帧序号，接收端据此重组/去重
//  8..9   frag_index     当前分片序号（0-based）
// 10..11  frag_count     本帧总分片数
// 12..15 frame_size      整帧 JPEG 字节数
// 16..19 payload_size    本分片 JPEG 字节数
constexpr uint32_t kFrameMagic = 0x5254534C;  // "LSTR" (LE bytes: L S T R)

#pragma pack(push, 1)
struct FrameHeader {
    uint32_t magic;
    uint32_t frame_seq;
    uint16_t frag_index;
    uint16_t frag_count;
    uint32_t frame_size;
    uint32_t payload_size;
};
#pragma pack(pop)
static_assert(sizeof(FrameHeader) == 20, "FrameHeader must be 20 bytes");

// MTU excludes the Ethernet link header. UDP adds an IPv4 and UDP header.
constexpr unsigned fragmentMtuOverhead(bool udp) {
    return sizeof(FrameHeader) + (udp ? 20u + 8u : 0u);
}

// ---------------------------------------------------------------------------
// 3. 共享内存输出（接收端 -> AI 推理程序）
// ---------------------------------------------------------------------------
// 三段轮转，避免 AI 读取时接收端覆盖同一块像素。
// AI 侧流程：OpenFileMapping -> MapViewOfFile -> 读 ShmHeader.write_index
//           -> 读取 slots[write_index] -> 可选等待 Event 新帧通知。
// 名称：Local\\LanStreamFrame_v1 / Local\\LanStreamFrameReady_v1
constexpr uint32_t kShmMagic = 0x4D524653;      // "SFRM"
constexpr int      kShmSlots = 3;
constexpr const char* kShmName  = "Local\\LanStreamFrame_v1";
constexpr const char* kEventName = "Local\\LanStreamFrameReady_v1";

#pragma pack(push, 1)
struct ShmHeader {
    uint32_t magic;          // kShmMagic
    int32_t  width;
    int32_t  height;
    int32_t  channels;       // 固定 4 (BGRA)
    volatile long write_index;  // 最新帧槽位，0..kShmSlots-1
    uint32_t frame_seq;
    uint64_t timestamp_ns;   // 接收端完成解码的 QPC 时间（纳秒）
    uint32_t slot_stride;    // 每槽字节数 = width*height*4
    uint32_t reserved;
};
#pragma pack(pop)
// x64 Windows: long 为 4 字节，#pragma pack(1) 无填充，实测 40 字节。
static_assert(sizeof(ShmHeader) == 40, "ShmHeader must be 40 bytes");

inline size_t shm_total_size(int width, int height) {
    return sizeof(ShmHeader) + static_cast<size_t>(width) * static_cast<size_t>(height) * 4 * kShmSlots;
}

inline unsigned char* shm_slot(unsigned char* base, int index) {
    auto* h = reinterpret_cast<ShmHeader*>(base);
    return base + sizeof(ShmHeader) + static_cast<size_t>(index) * h->slot_stride;
}

// ---------------------------------------------------------------------------
// 4. 配置文件字段（同名 INI，两端各读所需字段）
// ---------------------------------------------------------------------------
// [Sender]
//   protocol       = ether          ; ether|udp，缺省 ether；旧配置无此项仍按 ETHER
//   port           = 4456           ; UDP 目标端口；ETHER 模式忽略
//   target_ip      = 192.168.1.20   ; 副机网卡 IP；UDP 模式为必填
//   target_mac     =                ; 仅 ETHER 用，留空则由 target_ip 自动 ARP 解析
//   adapter_guid   =                ; ETHER: Npcap 适配器；UDP: 绑定该网卡 IPv4，留空走 OS 路由
//   crop           = 640            ; 中心裁剪边长，禁止全屏
//   fps            = 240
//   quality        = 100
//   max_payload    = 1400           ; UDP 建议 1200（见 kDefaultPort 注释）
//
// [Receiver]
//   protocol       = ether          ; auto|ether|udp，缺省 ether；旧配置无此项仍按 ETHER
//   listen_port    = 4456           ; UDP 监听端口；ETHER 模式忽略
//   adapter_guid   =                ; 仅 ETHER 用；UDP 模式不需要
//   udp_forward_ip =                ; 留空则不转发
//   udp_forward_port = 4455

}  // namespace ether_stream

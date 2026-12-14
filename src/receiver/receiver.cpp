// ether_stream/receiver/receiver.cpp
// 用途：2.5G 直连 / UDP · 原始以太网帧接收端（Win32 控制台，C++17）
// 入口：runReceiver（单 exe 由 wWinMain 按 --engine receiver 分派）；旧控制台 argv[1] 仍兼容。
// 配置覆盖：setReceiverConfigPath(宽路径) 供 GUI 自派生，中文/空格路径走宽字符存在性检查。
// 依赖：wpcap.dll(Npcap 运行时，仅 ETHER/auto)、turbojpeg、ws2_32；错误处理见 ..\common\errors.h
// 配置节：[Receiver] protocol/listen_port/adapter_guid/udp_forward_ip/udp_forward_port；[Sender] crop
//
// protocol：ether=仅 Npcap 抓包；udp=仅 Winsock UDP（无需 Npcap/管理员）；
//           auto=UDP 线程 + ETHER 主循环（Npcap 失败只 WARN，仍跑 UDP）。
// 线上帧：ETHER=以太网头(14B)+FrameHeader(20B)+payload；UDP=FrameHeader(20B)+payload。
// 输出：三槽共享内存(BGRA 4B/像素) + Event 通知 AI 推理进程；两路共用互斥锁保护解码+发布。

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "iphlpapi.lib")

#include <turbojpeg.h>
#include "../common/ndi_receive.h"
#include "../common/screenshot.h"
#include "../common/jpeg_quality.h"

#include "..\common\protocol.h"
#include "..\common\errors.h"
#include "..\common\udp_socket.h"
#include "frame_reassembly.h"
#include "..\common\ini_reader.h"

#ifdef WIN32_LEAN_AND_MEAN
#undef WIN32_LEAN_AND_MEAN  // npcap_loader.h 会重新定义，避免告警
#endif
#ifdef NOMINMAX
#undef NOMINMAX  // npcap_loader.h 会重新定义，避免告警
#endif
#include "..\common\npcap_loader.h"
#include "..\common\errors.h"

#include <atomic>
#include <array>
#include <cctype>
#include <cerrno>
#include <climits>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <optional>
#include <share.h>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace ether_stream;
using es::err::RateState;

// ---------------------------------------------------------------------------
// 常量
// ---------------------------------------------------------------------------
static constexpr int      kSnapLen        = 65535;
static constexpr int      kReadTimeoutMs  = 1000;     // 毫秒：pcap 读超时，兼顾退出响应
static constexpr int      kFlagsPromisc   = Npcap::kPromiscuous | Npcap::kMaxResponsiveness;
static constexpr uint32_t kLoopbackFlag   = 0x01;   // PCAP_IF_LOOPBACK
// 协议不匹配强提示：5 秒 0 帧一次性告警（不刷屏）。
static constexpr uint64_t kNoFrameHintMs = 5000;
static constexpr uint64_t kStatsIntervalMs = 2000;  // 毫秒：统计打印间隔
static constexpr int      kCropMin        = 16;     // 像素：配置 crop 下限
static constexpr int      kCropMax        = 4096;   // 像素：配置 crop 上限

// 热路径限频状态（首次立即，之后每 2 秒最多一次）
static es::err::RateState g_invalidRate;
static es::err::RateState g_dimRate;
static es::err::RateState g_decodeRate;
static es::err::RateState g_reasmRate;

// 延迟测试专用：设置 ETHER_LATENCY_LOG 后，每帧记录发布 QPC 时间。
// 同一台机器上与发送端采集 QPC 直接相减即可，不改变协议。
static FILE* g_latencyLog = nullptr;

static const char* kBpfFilter = "ether proto 0x88b5";

// 协议模式：ether=仅 ETHER；udp=仅 UDP；auto=两路并行。
enum class ProtoMode { Ether, Udp, Auto };

static std::atomic<bool> g_stop{false};
static std::atomic<uint64_t> g_udpPackets{0};
static std::atomic<uint64_t> g_udpFrames{0};
static std::atomic<uint64_t> g_udpRawFrames{0};  // 其中裸 JPEG 单包帧数
static std::atomic<uint64_t> g_udpDrop{0};
static std::atomic<uint64_t> g_udpDecodeErr{0};
static std::atomic<uint64_t> g_udpInvalid{0};
static std::atomic<uint64_t> g_udpTimeout{0};

// 接收端耗时统计：最后分片到达 -> 解码完成 -> 共享内存写入（2 秒窗口）
struct LatencyStat {
    std::atomic<uint64_t> us{0};
    std::atomic<uint64_t> cnt{0};
    std::atomic<uint64_t> maxUs{0};
};
static LatencyStat g_decodeStat;   // 最后分片到达 -> 解码完成
static LatencyStat g_publishStat;  // 解码完成 -> 共享内存写入
static LatencyStat g_udpDecodeStat;   // UDP：完整帧到达 -> 解码完成
static LatencyStat g_udpPublishStat;  // UDP：解码完成 -> 共享内存发布

static void addLatency(LatencyStat& s, uint64_t us) {
    s.us.fetch_add(us);
    s.cnt.fetch_add(1);
    uint64_t cur = s.maxUs.load();
    while (us > cur && !s.maxUs.compare_exchange_weak(cur, us)) {}
}

static BOOL WINAPI ctrl_handler(DWORD) {
    g_stop.store(true);
    return TRUE;
}

// ---------------------------------------------------------------------------
// 工具
// ---------------------------------------------------------------------------
static std::string exe_dir_file(const char* name) {
    char path[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, path, MAX_PATH);
    std::string s(path);
    size_t p = s.find_last_of("\\/");
    std::string dir = (p == std::string::npos) ? std::string(".\\") : s.substr(0, p + 1);
    return dir + name;
}

static bool contains_ci(const char* hay, const char* needle) {
    if (!hay || !needle) return false;
    std::string h(hay), n(needle);
    for (char& c : h) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    for (char& c : n) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return h.find(n) != std::string::npos;
}

static uint64_t qpc_ns() {
    static LARGE_INTEGER freq = []() {
        LARGE_INTEGER f{}; QueryPerformanceFrequency(&f); return f;
    }();
    LARGE_INTEGER cnt{};
    QueryPerformanceCounter(&cnt);
    if (freq.QuadPart <= 0) return 0;
    uint64_t sec = static_cast<uint64_t>(cnt.QuadPart / freq.QuadPart);
    uint64_t rem = static_cast<uint64_t>(cnt.QuadPart % freq.QuadPart);
    return sec * 1000000000ULL + rem * 1000000000ULL / static_cast<uint64_t>(freq.QuadPart);
}

static uint64_t now_ms() {
    using clock = std::chrono::steady_clock;
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            clock::now().time_since_epoch()).count());
}

// ---------------------------------------------------------------------------
// 配置
// ---------------------------------------------------------------------------
struct Config {
    std::string config_path;
    std::string adapter_guid;
    std::string forward_ip;
    int         forward_port = 0;
    bool        forward_obs = false;
    bool        forward_lstr = false;
    bool        ndi = false;
    std::string ndiSource;
    int         quality = 95;
    int         crop = 640;
    ProtoMode   protocol = ProtoMode::Ether;  // 缺省 ETHER：旧 config 无 protocol 仍按 ETHER
    uint16_t    listen_port = ether_stream::kDefaultPort;
    bool        fatal = false;                // 配置文件硬错误：禁止用缺省值继续运行
};

// 引擎模式配置覆盖（GUI 自派生传入绝对路径，含中文/空格）。
// 宽字符原件用于存在性检查；窄路径保留 UTF-8 字节供 IniReader。
static std::wstring g_engineConfigOverrideW;
void setReceiverConfigPath(const std::wstring& p) { g_engineConfigOverrideW = p; }

// 与 IniReader::openBinary 同口径：UTF-8 优先，非法字节回退 CP_ACP。
static std::wstring configPathToWide(const std::string& s) {
    if (s.empty()) return {};
    int n = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.c_str(), -1, nullptr, 0);
    UINT cp = CP_UTF8;
    if (n <= 0) {
        cp = CP_ACP;
        n = ::MultiByteToWideChar(cp, 0, s.c_str(), -1, nullptr, 0);
    }
    if (n <= 0) return {};
    std::wstring w(static_cast<size_t>(n), L'\0');
    ::MultiByteToWideChar(cp, 0, s.c_str(), -1, &w[0], n);
    w.resize(static_cast<size_t>(n - 1));
    return w;
}

static Config load_config(int argc, char* argv[]) {
    Config c;
    std::wstring widePath;
    if (!g_engineConfigOverrideW.empty()) {
        // GUI 传入宽路径：存在性检查必须走宽字符 API，否则中文字节被误判不存在。
        widePath = g_engineConfigOverrideW;
        c.config_path = es::err::wideToUtf8(widePath);
    } else if (argc > 1 && argv[1] && argv[1][0]) {
        char full[MAX_PATH] = {};
        if (GetFullPathNameA(argv[1], MAX_PATH, full, nullptr)) c.config_path = full;
        else c.config_path = argv[1];
        widePath = configPathToWide(c.config_path);
    } else {
        c.config_path = exe_dir_file("config.ini");
        widePath = configPathToWide(c.config_path);
    }
    if (widePath.empty()) widePath = configPathToWide(c.config_path);
    if (GetFileAttributesW(widePath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        es::err::config(c.config_path.c_str(), "Receiver", "config.ini", "文件不存在",
                        "文件须存在且为 GBK/ANSI 或 UTF-8 无 BOM/BOM ini",
                        "回控制面板选【1 配置向导】生成 config.ini，或确认启动参数指向正确的 ini 文件。");
        c.fatal = true;
        return c;
    }
    // BOM 容错：记事本 UTF-8 另存带 EF BB BF；GetPrivateProfileStringA 会把节名读成 "?Receiver"，
    // 导致 protocol 读空后静默按 ETHER。改用 IniReader 去 BOM + 大小写不敏感键。
    IniReader ini(c.config_path);
    if (!ini.loaded()) {
        es::err::config(c.config_path.c_str(), "Receiver", "config.ini", "无法读取",
                        ini.error().c_str(), "确认文件未被占用且有读取权限。");
        c.fatal = true;
        return c;
    }
    if (ini.hasUtf16Bom()) {
        es::err::config(c.config_path.c_str(), "Receiver", "config.ini", "UTF-16 BOM",
                        "仅支持 GBK/ANSI 或 UTF-8（含 BOM）ini",
                        "请用控制面板【1 配置向导】另存为 ANSI/GBK 或 UTF-8 无 BOM 后重试。");
        c.fatal = true;
        return c;  // 明确报错且不静默换配置
    }
    // 空文件：IniReader 会 loaded_=true，但没有任何配置项；明确提示一次，避免“静默套默认”。
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (GetFileAttributesExW(widePath.c_str(), GetFileExInfoStandard, &fad) &&
        fad.nFileSizeHigh == 0 && fad.nFileSizeLow == 0) {
        es::err::log("[警告] 配置文件为空：%s；已按默认值启动（ETHER / 4456 / crop640）。"
                     "若非预期，请回控制面板选【1 配置向导】重新生成。",
                     c.config_path.c_str());
    }
    auto iniGet = [&](const char* section, std::initializer_list<const char*> keys,
                      const char* def) -> std::string {
        for (const char* key : keys) {
            std::string s = ini.get(section, key, "");
            size_t aa = s.find_first_not_of(" \t\r\n");
            if (aa == std::string::npos) continue;
            size_t bb = s.find_last_not_of(" \t\r\n");
            return s.substr(aa, bb - aa + 1);
        }
        return def ? std::string(def) : std::string();
    };
    auto parseInt = [&](const char* section, const char* key, const std::string& raw,
                        int def, int lo, int hi) -> int {
        if (raw.empty()) return def;
        errno = 0;
        char* end = nullptr;
        long long v = std::strtoll(raw.c_str(), &end, 10);
        if (end == raw.c_str() || (end && *end != '\0') || errno == ERANGE ||
            v < lo || v > hi) {
            char range[64];
            std::snprintf(range, sizeof(range), "%d..%d，默认 %d", lo, hi, def);
            es::err::config(c.config_path.c_str(), section, key, raw.c_str(),
                            range, "改回合法整数，或运行控制面板选【1 配置向导】重新生成。");
            return def;
        }
        return static_cast<int>(v);
    };
    c.adapter_guid = iniGet("Receiver", {"adapter_guid", "AdapterGuid"}, "");
    // protocol 缺省 ether；auto/udp/ether 三种。非法值 warn 并回退 ether。
    std::string proto = iniGet("Receiver", {"protocol", "Protocol"}, "ether");
    for (char& ch : proto) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (proto == "udp") c.protocol = ProtoMode::Udp;
    else if (proto == "auto") c.protocol = ProtoMode::Auto;
    else if (proto == "ndi") c.ndi = true;
    else if (proto != "ether") {
        es::err::config(c.config_path.c_str(), "Receiver", "protocol", proto.c_str(),
                        "auto|ether|udp|ndi（留空=ether）",
                        "回控制面板【1 配置向导】重选连接方式；或直接改 config.ini。");
    }
    std::string sportListen = iniGet("Receiver", {"listen_port", "ListenPort"}, "4456");
    c.listen_port = static_cast<uint16_t>(
        parseInt("Receiver", "listen_port", sportListen,
                 static_cast<int>(ether_stream::kDefaultPort), 1, 65535));
    c.forward_ip   = iniGet("Receiver", {"udp_forward_ip", "UdpForwardIp"}, "");
    const std::string forwardFormat = iniGet("Receiver", {"udp_forward_format"}, "jpeg");
    if (forwardFormat != "jpeg" && forwardFormat != "obs" && forwardFormat != "lstr") {
        es::err::config(c.config_path.c_str(), "Receiver", "udp_forward_format", forwardFormat.c_str(),
                        "jpeg、obs 或 lstr", "修改 udp_forward_format 后重启。");
        c.forward_ip.clear();
    }
    c.forward_obs = forwardFormat == "obs";
    c.forward_lstr = forwardFormat == "lstr";
    c.ndiSource = iniGet("Receiver", {"ndi_source"}, "");
    c.quality = ether_stream::jpegQuality(
        parseInt("Sender", "quality", iniGet("Sender", {"quality"}, "95"), 95, 1, 100));
    std::string sport = iniGet("Receiver", {"udp_forward_port", "UdpForwardPort"}, "");
    std::string scrop = iniGet("Sender", {"crop", "Crop"}, "640");
    c.forward_port = sport.empty()
        ? 0
        : parseInt("Receiver", "udp_forward_port", sport, 0, 0, 65535);
    if (!c.forward_ip.empty() && c.forward_port == 0) {
        es::err::config(c.config_path.c_str(), "Receiver", "udp_forward_port", "",
                        "1..65535，和 udp_forward_ip 必须同时填写",
                        "补上转发端口，或清空 udp_forward_ip 关闭 UDP 转发。");
        c.forward_ip.clear();
    } else if (c.forward_ip.empty() && c.forward_port != 0) {
        es::err::config(c.config_path.c_str(), "Receiver", "udp_forward_ip", "",
                        "合法 IPv4，和 udp_forward_port 必须同时填写",
                        "补上转发目标 IP，或清空 udp_forward_port 关闭 UDP 转发。");
        c.forward_port = 0;
    }
    c.crop = parseInt("Sender", "crop", scrop, 640, kCropMin, kCropMax);
    return c;
}

// ---------------------------------------------------------------------------
// 按实际链路速率选最快且 OperStatus=Up 的网卡（不依赖描述字符串）。
// 返回空串表示速率查询失败或全部网卡非 Up，调用方回退描述匹配并给警告。
static std::string fastest_by_link_speed(Npcap::pcap_if* devs) {
    ULONG size = 0;
    DWORD rc = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_ALL_INTERFACES,
                                    nullptr, nullptr, &size);
    if (rc != ERROR_BUFFER_OVERFLOW) return {};
    std::vector<uint8_t> buf(size);
    auto* head = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
    rc = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_ALL_INTERFACES,
                              nullptr, head, &size);
    if (rc != NO_ERROR) return {};
    auto norm = [](const std::string& s) {
        std::string r;
        for (unsigned char c : s) {
            if (c == '{' || c == '}' || c == ' ' || c == '\t') continue;
            r.push_back(static_cast<char>(tolower(c)));
        }
        return r;
    };
    // 只认真实以太网口：IfType=6 且 MAC 6 字节。排除虚拟网卡的虚假高速率。
    std::vector<std::pair<std::string, std::pair<ULONG64, DWORD>>> speeds;
    for (auto* a = head; a; a = a->Next) {
        if (!a->AdapterName) continue;
        if (a->IfType != 6 /* IF_TYPE_ETHERNET_CSMACD */) continue;
        if (a->PhysicalAddressLength != 6) continue;
        if (a->TransmitLinkSpeed == 0) continue;
        speeds.push_back({norm(a->AdapterName), {a->TransmitLinkSpeed, a->OperStatus}});
    }
    std::string best;
    ULONG64 bestSpeed = 0;
    for (auto* d = devs; d; d = d->next) {
        if (!d->name || (d->flags & kLoopbackFlag) != 0) continue;
        std::string nm(d->name);
        size_t l = nm.find('{');
        size_t r = nm.find('}', l == std::string::npos ? 0 : l);
        if (l == std::string::npos || r == std::string::npos) continue;
        std::string g = norm(nm.substr(l, r - l + 1));
        for (const auto& kv : speeds) {
            if (kv.first != g) continue;
            if (kv.second.second != 1 /* IfOperStatusUp */) break;
            if (kv.second.first > bestSpeed) {
                bestSpeed = kv.second.first;
                best = d->name;
            }
            break;
        }
    }
    return best;
}

// 网卡枚举/选择
// ---------------------------------------------------------------------------
static std::string select_adapter(Npcap& np, const std::string& configured) {
    char errbuf[256] = {};
    Npcap::pcap_if* devs = nullptr;
    if (np.findalldevs(&devs, errbuf) != 0 || !devs) {
        es::err::pcap("pcap_findalldevs(枚举网卡)", errbuf,
                      "以管理员权限运行控制面板；选【6 一键诊断】确认 Npcap 服务已启动。");
        return std::string();
    }

    std::printf("可用网卡列表（AdapterGuid 填 name 列）：\n");
    std::string first_nonloop;
    std::string best_25g;
    for (Npcap::pcap_if* d = devs; d; d = d->next) {
        const char* name = d->name ? d->name : "";
        const char* desc = d->description ? d->description : "";
        bool loopback = (d->flags & kLoopbackFlag) != 0;
        std::printf("  name=%s  loopback=%d  desc=%s\n", name, loopback ? 1 : 0, desc);
        if (!loopback) {
            if (first_nonloop.empty()) first_nonloop = name;
            if (best_25g.empty() && contains_ci(desc, "2.5")) best_25g = name;
        }
    }

    std::string chosen;
    if (!configured.empty()) {
        chosen = configured;
        bool found = false;
        for (Npcap::pcap_if* d = devs; d; d = d->next) {
            if (d->name && configured == d->name) { found = true; break; }
        }
        if (!found) {
            // 显式配置的 GUID 无效应立即失败，不得按配置盲目打开（会换成错误网卡或给出误导性 pcap 错误）。
            es::err::log("[错误] 对象=[Receiver] adapter_guid 当前值=%s 原因=配置的网卡不在 Npcap 网卡列表中（上方已打印可用列表）。"
                         "下一步：回控制面板选【1 配置向导】重选网卡；或把 config.ini [Receiver] adapter_guid 改为上方列表中的 name。",
                         configured.c_str());
            np.freealldevs(devs);
            return std::string();
        }
    } else {
        std::string bySpeed = fastest_by_link_speed(devs);
        if (!bySpeed.empty()) {
            chosen = bySpeed;
            std::printf("[信息] 按链路速率自动选择网卡：%s\n", chosen.c_str());
        } else {
            chosen = best_25g.empty() ? first_nonloop : best_25g;
            std::printf("[警告] 无法查询链路速率，按描述回退选择网卡：%s\n", chosen.c_str());
        }
        if (chosen.empty()) {
            std::printf("[错误] 未找到可用非 loopback 网卡。下一步：回控制面板选【1 配置向导】重选网卡，并检查网线/网卡驱动。\n");
        }
    }
    np.freealldevs(devs);
    return chosen;
}

// ---------------------------------------------------------------------------
// 共享内存
// ---------------------------------------------------------------------------
struct Shm {
    screenshot::Writer screenshots;
    HANDLE writer = nullptr;
    HANDLE map = nullptr;
    HANDLE event = nullptr;
    unsigned char* base = nullptr;
    int width = 0;
    int height = 0;
    // ETHER 主循环与 UDP 线程共用同一 SHM：互斥保护 取槽+解码+发布 全过程。
    std::mutex decodeMtx;

    bool create(int w, int h) {
        writer = ::CreateMutexW(nullptr, FALSE, L"Local\\LanStreamFrameWriter_v1");
        const DWORD writerError = ::GetLastError();
        if (!writer) {
            es::err::win32("建立共享内存发布端", writerError, "退出 LanStream 后重新打开接收端。");
            return false;
        }
        if (writerError == ERROR_ALREADY_EXISTS) {
            es::err::log("[错误] 当前 Windows 会话已有 LanStream 接收端在发布画面。"
                         "下一步：停止已运行的接收端，再点击“开始”。");
            return false;
        }
        width = w; height = h;
        size_t total = shm_total_size(w, h);
        map = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                                 0, static_cast<DWORD>(total), kShmName);
        DWORD mapErr = GetLastError();
        if (!map) {
            es::err::win32("创建共享内存", mapErr,
                           "查看系统错误。如果内存不足，可关闭其他程序或调小裁剪尺寸。");
            return false;
        }
        bool existed = (mapErr == ERROR_ALREADY_EXISTS);
        base = static_cast<unsigned char*>(
            MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, 0));
        if (!base) {
            es::err::win32("MapViewOfFile(共享内存)", GetLastError(),
                           "关闭其他接收端后重试。");
            return false;
        }
        // 同名对象可能已存在且尺寸更小；先查实际映射大小，禁止按新 total 盲目 memset 越界。
        size_t mappedBytes = 0;
        MEMORY_BASIC_INFORMATION mbi{};
        if (::VirtualQuery(base, &mbi, sizeof(mbi)) == sizeof(mbi))
            mappedBytes = mbi.RegionSize;
        if (existed && mappedBytes < total) {
            es::err::log("[错误] 对象=共享内存 期望至少=%zu 字节 实际=%zu 字节"
                         " 原因=已有共享内存对象尺寸不足（可能是旧版本、残留进程或损坏）。"
                         "下一步：关闭所有接收端与 AI 推理进程后重试；仍失败请重启系统释放残留对象。",
                         total, mappedBytes);
            UnmapViewOfFile(base); base = nullptr;
            CloseHandle(map); map = nullptr;
            return false;
        }
        auto* hdr = reinterpret_cast<ShmHeader*>(base);
        if (existed) {
            const bool valid = hdr->magic == kShmMagic && hdr->width > 0 && hdr->height > 0 &&
                hdr->channels == 4 &&
                hdr->slot_stride == static_cast<uint32_t>(hdr->width) *
                                    static_cast<uint32_t>(hdr->height) * 4u;
            if (!valid) {
                es::err::log("[错误] 对象=共享内存布局 原因=已有对象不是可识别的 LanStream 布局"
                             "（magic/尺寸/通道/stride 不符）。可能是旧版本或其他程序残留。"
                             "下一步：关闭所有接收端与 AI 推理进程后重试；仍失败请重启系统。");
                UnmapViewOfFile(base); base = nullptr;
                CloseHandle(map); map = nullptr;
                return false;
            }
            if (hdr->width != w || hdr->height != h) {
                es::err::log("[错误] 对象=共享内存布局 期望=%dx%d 实际=%dx%d"
                             " 原因=已有共享内存尺寸与当前 crop 不符（AI 端可能按旧尺寸解码）。"
                             "下一步：关闭所有接收端与 AI 推理进程后重试；"
                             "或把 config.ini [Sender] crop 改为 %dx%d 与已有布局一致。",
                             w, h, hdr->width, hdr->height, hdr->width, hdr->height);
                UnmapViewOfFile(base); base = nullptr;
                CloseHandle(map); map = nullptr;
                return false;
            }
            // 复用已有布局，避免 stride 不一致写越界
            width = hdr->width;
            height = hdr->height;
            hdr->timestamp_ns = 0;
            std::printf("[信息] 复用已有共享内存布局 %dx%d BGRA。\n", width, height);
        } else {
            // 新建页文件映射由系统清零，像素在发布前写入。
            hdr->magic = kShmMagic;
            hdr->width = width;
            hdr->height = height;
            hdr->channels = 4;
            hdr->write_index = 0;
            hdr->frame_seq = 0;
            hdr->timestamp_ns = 0;
            hdr->slot_stride = static_cast<uint32_t>(width) *
                               static_cast<uint32_t>(height) * 4u;
            hdr->reserved = 0;
        }
        event = CreateEventA(nullptr, FALSE, FALSE, kEventName);
        if (!event) {
            es::err::win32("CreateEvent(共享内存通知)", GetLastError(),
                           "AI 端将收不到帧通知，可轮询 write_index 替代；重启后重试。");
        }
        return true;
    }

    // 取下一槽：只读取当前 write_index，不写共享内存。
    // 调用方用 tjDecompress2 直接解到返回的槽位；失败帧不调用 publish。
    int next_slot_index() const {
        if (!base) return -1;
        auto* hdr = reinterpret_cast<ShmHeader*>(base);
        int cur = static_cast<int>(InterlockedCompareExchange(&hdr->write_index, 0, 0));
        int next = (cur + 1) % kShmSlots;
        return next < 0 ? 0 : next;
    }

    void publish(int next, uint32_t seq) {
        if (!base || next < 0 || next >= kShmSlots) return;
        auto* hdr = reinterpret_cast<ShmHeader*>(base);
        hdr->frame_seq = seq;
        hdr->timestamp_ns = qpc_ns();
        // InterlockedExchange 兼具全屏障：tjDecompress2 已完成像素写入，后发布槽位
        InterlockedExchange(&hdr->write_index, static_cast<long>(next));
        if (event) SetEvent(event);
        screenshots.sample(shm_slot(base, next), width, height, width * 4);
    }

    ~Shm() {
        if (base) { UnmapViewOfFile(base); base = nullptr; }
        if (map) { CloseHandle(map); map = nullptr; }
        if (event) { CloseHandle(event); event = nullptr; }
        if (writer) { CloseHandle(writer); writer = nullptr; }
    }
    Shm() = default;
    Shm(const Shm&) = delete;
    Shm& operator=(const Shm&) = delete;
};

// ---------------------------------------------------------------------------
// UDP 转发（非阻塞；发送失败限频报告，不影响主流程）
// ---------------------------------------------------------------------------
struct UdpForward {
    SOCKET sock = INVALID_SOCKET;
    sockaddr_in addr{};
    bool wsa = false;
    std::string targetIp;
    int targetPort = 0;
    bool obs = false;
    bool lstr = false;
    bool obsBatch = false;
    static constexpr DWORD kObsPacketSize = 1024;
    uint32_t sequence = 0;
    es::err::RateState failRate;
    es::err::RateState sizeRate;

    bool init(const std::string& ip, int port, bool useObs, const std::string& configPath,
              bool batchObs = false) {
        const std::string& cfg_path_hint = configPath;
        if (ip.empty() || port <= 0) return false;
        WSADATA wsa_data{};
        if (WSAStartup(MAKEWORD(2, 2), &wsa_data) != 0) {
            es::err::win32("WSAStartup(UDP转发)", WSAGetLastError(),
                           "跳过 UDP 转发（不影响主流程）；确认 Winsock 正常后重试。");
            return false;
        }
        wsa = true;
        sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (sock == INVALID_SOCKET) {
            es::err::win32("socket(UDP转发)", WSAGetLastError(),
                           "跳过 UDP 转发（不影响主流程）；检查系统资源后重试。");
            return false;
        }
        u_long nonblock = 1;
        ioctlsocket(sock, FIONBIO, &nonblock);
        addr.sin_family = AF_INET;
        addr.sin_port = htons(static_cast<u_short>(port));
        if (inet_pton(AF_INET, ip.c_str(), &addr.sin_addr) != 1) {
            es::err::config(cfg_path_hint, "Receiver", "udp_forward_ip", ip.c_str(),
                            "合法 IPv4 地址",
                            "用控制面板【1 配置向导】重填，或留空关闭 UDP 转发。");
            closesocket(sock); sock = INVALID_SOCKET;
            return false;
        }
        targetIp = ip;
        targetPort = port;
        obs = useObs;
        if (obs && batchObs) {
            // Keep local OBS consumers on individual datagrams. A segmented
            // burst can overrun their socket buffers even when send succeeds.
            const bool loopback = (ntohl(addr.sin_addr.s_addr) >> 24) == 127;
            obsBatch = !loopback && WSASetUdpSendMessageSize(sock, kObsPacketSize) == 0;
            std::printf("[信息] OBS UDP 发送：%s。\n", obsBatch ? "系统批量分包" : "逐包兼容发送");
        }
        std::printf("[信息] UDP 转发已启用：%s:%d，格式=%s\n", ip.c_str(), port,
                    obs ? "OBS UDP（固定 1024B，末包补零）" : lstr ? "常规 UDP（LSTR）" : "单包 JPEG");
        return true;
    }
    void send(const unsigned char* data, size_t len) {
        if (sock == INVALID_SOCKET || len == 0) return;
        if (lstr) {
            std::lock_guard<std::mutex> lock(obsMutex);
            constexpr size_t payload = ether_stream::kDefaultMaxPayload;
            const size_t fragments = (len + payload - 1) / payload;
            if (fragments > 4096) {
                es::err::logRate(sizeRate, "[警告] LSTR 转发帧过大。请降低裁剪或 JPEG 质量。");
                return;
            }
            unsigned char packet[sizeof(ether_stream::FrameHeader) + payload];
            const uint32_t seq = ++sequence;
            for (size_t index = 0; index < fragments; ++index) {
                const auto count = std::min(payload, len - index * payload);
                const ether_stream::FrameHeader header{ether_stream::kFrameMagic, seq,
                    static_cast<uint16_t>(index), static_cast<uint16_t>(fragments),
                    static_cast<uint32_t>(len), static_cast<uint32_t>(count)};
                std::memcpy(packet, &header, sizeof(header));
                std::memcpy(packet + sizeof(header), data + index * payload, count);
                if (!sendPacket(packet, sizeof(header) + count)) return;
            }
            return;
        }
        if (obs) {
            std::lock_guard<std::mutex> lock(obsMutex);
            constexpr size_t packetSize = kObsPacketSize;
            constexpr size_t maxBatch = 63 * packetSize;
            if (obsBatch) {
                const std::array<char, packetSize> zeros{};
                size_t offset = 0;
                while (offset < len) {
                    const size_t count = std::min(maxBatch, len - offset);
                    const auto padding = (packetSize - count % packetSize) % packetSize;
                    WSABUF buffers[]{
                        {static_cast<ULONG>(count), reinterpret_cast<char*>(const_cast<unsigned char*>(data + offset))},
                        {static_cast<ULONG>(padding), const_cast<char*>(zeros.data())}
                    };
                    DWORD sent = 0;
                    if (WSASendTo(sock, buffers, padding ? 2 : 1, &sent, 0,
                                  reinterpret_cast<const sockaddr*>(&addr), sizeof(addr), nullptr, nullptr) != 0) {
                        // Resume from the first unsent datagram after disabling segmentation.
                        if (WSASetUdpSendMessageSize(sock, 0) != 0) {
                            logSendError(WSAGetLastError());
                            return;
                        }
                        obsBatch = false;
                        std::printf("[信息] OBS UDP 批量发送不可用，已切换到逐包发送。\n");
                        break;
                    }
                    offset += count;
                }
                data += offset;
                len -= offset;
            }
            for (size_t offset = 0; offset < len; offset += packetSize) {
                const size_t count = std::min(packetSize, len - offset);
                if (count == packetSize) {
                    if (!sendPacket(data + offset, count)) return;
                } else {
                    unsigned char tail[packetSize]{};
                    std::memcpy(tail, data + offset, count);
                    sendPacket(tail, packetSize);
                }
            }
            return;
        }
        if (len > 65507) {
            es::err::logRate(sizeRate,
                "[警告] UDP 转发跳过：数据=%zu 字节，超过 UDP 单包上限 65507；"
                "下一步=降低 quality 或 crop，或按接收软件要求选择 OBS UDP 分包。",
                len);
            return;
        }
        sendPacket(data, len);
    }
    bool sendPacket(const unsigned char* data, size_t len) {
        const int rc = sendto(sock, reinterpret_cast<const char*>(data),
                              static_cast<int>(len), 0,
                              reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
        if (rc == SOCKET_ERROR) {
            logSendError(WSAGetLastError());
            return false;
        }
        return true;
    }
    void logSendError(int err) {
        es::err::logRate(failRate,
                "[警告] UDP 转发失败：目标=%s:%d WSA错误=%d 系统含义=%s；"
                "下一步=检查目标 IP/端口/防火墙，或留空 udp_forward_ip 关闭转发。",
                targetIp.c_str(), targetPort, err,
                es::err::win32Reason(static_cast<DWORD>(err)).c_str());
    }
    std::mutex obsMutex;
    ~UdpForward() {
        if (sock != INVALID_SOCKET) { closesocket(sock); sock = INVALID_SOCKET; }
        if (wsa) { WSACleanup(); wsa = false; }
    }
    UdpForward() = default;
    UdpForward(const UdpForward&) = delete;
    UdpForward& operator=(const UdpForward&) = delete;
};

// ---------------------------------------------------------------------------
// UDP 接收线程参数：协议=udp/auto 时启用。
// 线程内独立 tjhandle 与重组表；解码+发布由 Shm::decodeMtx 与 ETHER 主循环互斥。
struct UdpThreadCtx {
    ether_stream::UdpReceiver* sock = nullptr;
    Shm* shm = nullptr;
    UdpForward* fwd = nullptr;
    std::string configPath;
    Config* cfg = nullptr;
};

static void udpThreadMain(UdpThreadCtx& ctx) {
    std::vector<unsigned char> buf(65535);
    FrameReassembly reassembly;
    RateState invalidRate, dimRate, decodeRate, reasmRate, udpRate;
    tjhandle dec = tjInitDecompress();
    if (!dec) {
        es::err::log("[错误] 对象=UDP线程JPEG解码器 原因=tjInitDecompress 返回空句柄。"
                     "下一步：确认 turbojpeg.dll 存在且版本匹配。");
        return;
    }
    auto cleanup_stale = [&](uint64_t now) {
        reassembly.expire(now, [&](uint32_t seq) {
            g_udpTimeout.fetch_add(1);
            es::err::logRate(reasmRate,
                "[警告] UDP 帧序号=%u 分片未在 %llu 毫秒内收齐，已丢弃。"
                "下一步：检查 WiFi 信号或网线连接是否稳定。",
                seq, static_cast<unsigned long long>(FrameReassembly::kTimeoutMs));
        });
    };
    auto invalid_packet = [&](uint32_t seq, const char* reason) {
        g_udpInvalid.fetch_add(1);
        es::err::logRate(invalidRate,
            "[警告] UDP 帧序号=%u 非法包，原因=%s。下一步：确认两端协议版本、crop、port 一致，"
            "排除其他程序向该端口发包。", seq, reason);
    };
    // 裸 JPEG 与重组帧共用：JPEG 头校验、尺寸校验、取槽、解码、发布。
    auto decode_and_publish = [&](const unsigned char* data, size_t dataSize,
                                  uint32_t seq, const char* kind) -> bool {
        const auto tStart = std::chrono::steady_clock::now();
        int jw = 0, jh = 0, js = 0, jc = 0;
        if (tjDecompressHeader3(dec, data, static_cast<unsigned long>(dataSize),
                                &jw, &jh, &js, &jc) != 0) {
            g_udpDecodeErr.fetch_add(1);
            es::err::logRate(dimRate,
                "[错误] %s 帧序号=%u JPEG 头读取失败：%s。"
                "下一步：确认 JPEG 完整、两端 turbojpeg 版本一致。",
                kind, seq, tjGetErrorStr2(dec));
            return false;
        }
        if (jw != ctx.shm->width || jh != ctx.shm->height) {
            g_udpDecodeErr.fetch_add(1);
            es::err::logRate(dimRate,
                "[错误] %s 帧序号=%u 尺寸不符：期望=%dx%d 实际=%dx%d。原因：两端 crop 不一致。"
                "下一步：统一两端 config.ini [Sender] crop 后重启。",
                kind, seq, ctx.shm->width, ctx.shm->height, jw, jh);
            return false;
        }
        std::lock_guard<std::mutex> lock(ctx.shm->decodeMtx);
        const int nextSlot = ctx.shm->next_slot_index();
        if (nextSlot < 0) {
            g_udpDecodeErr.fetch_add(1);
            es::err::logRate(decodeRate,
                "[错误] %s 帧序号=%u 无法取得共享内存槽位。下一步：检查共享内存初始化。",
                kind, seq);
            return false;
        }
        unsigned char* slot = shm_slot(ctx.shm->base, nextSlot);
        if (tjDecompress2(dec, data, static_cast<unsigned long>(dataSize), slot,
                          ctx.shm->width, ctx.shm->width * 4, ctx.shm->height,
                          TJPF_BGRA, 0) != 0) {
            g_udpDecodeErr.fetch_add(1);
            es::err::logRate(decodeRate,
                "[错误] %s 帧序号=%u JPEG 解码失败：%s。下一步：确认 JPEG 完整、crop 一致。",
                kind, seq, tjGetErrorStr2(dec));
            return false;
        }
        const auto tDecoded = std::chrono::steady_clock::now();
        addLatency(g_udpDecodeStat, static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(tDecoded - tStart).count()));
        ctx.shm->publish(nextSlot, seq);
        addLatency(g_udpPublishStat, static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - tDecoded).count()));
        if (g_latencyLog && std::strstr(kind, "裸JPEG") == nullptr) {
            const uint64_t pubUs = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count());
            std::fprintf(g_latencyLog, "R,%u,%llu\n", seq,
                         static_cast<unsigned long long>(pubUs));
            std::fflush(g_latencyLog);
        }
        g_udpFrames.fetch_add(1);
        return true;
    };

    while (!g_stop.load()) {
        uint32_t fromIp = 0;
        uint16_t fromPort = 0;
        int r = ctx.sock->recv(buf.data(), buf.size(), &fromIp, &fromPort);
        const uint64_t now = now_ms();
        cleanup_stale(now);
        if (r == 0) continue;
        if (r < 0) {
            es::err::logRate(udpRate,
                "[错误] 对象=UDP接收 原因=recvfrom 失败。下一步：检查网络接口/防火墙；重启接收端。");
            // 持久非超时错误会令 recvfrom 立即返回：睡 10ms 打断忙等，正常路径不受影响。
            ::Sleep(10);
            continue;
        }
        // 裸 JPEG 单包：首字节 FF D8；兼容 OBS / OBS --raw，也允许
        // 发送端在 JPEG>60000B 时自动回退 LSTR 分片。
        if (r >= 2 && buf[0] == 0xFF && buf[1] == 0xD8) {
            g_udpPackets.fetch_add(1);
            ctx.fwd->send(buf.data(), static_cast<size_t>(r));
            // frame_seq 仅信息性：裸 JPEG 用本地计数，重组/ETHER 用发送端 seq；
            // AUTO 双路可能非单调。消费者请用 write_index + Event 判定新帧。
            const uint32_t seq = static_cast<uint32_t>(g_udpFrames.load() + 1);
            if (decode_and_publish(buf.data(), static_cast<size_t>(r),
                                   seq, "UDP 裸JPEG")) {
                g_udpRawFrames.fetch_add(1);
            }
            continue;
        }
        if (static_cast<size_t>(r) < sizeof(FrameHeader)) {
            invalid_packet(0, "UDP 包长不足 20 字节"); continue;
        }
        g_udpPackets.fetch_add(1);
        FrameHeader fh{};
        std::memcpy(&fh, buf.data(), sizeof(fh));
        if (fh.magic != kFrameMagic) { invalid_packet(fh.frame_seq, "帧头 magic 不符"); continue; }
        if (fh.payload_size > static_cast<size_t>(r) - sizeof(FrameHeader)) {
            invalid_packet(fh.frame_seq, "UDP 包实际长度小于声明长度"); continue;
        }
        const uint64_t source = (static_cast<uint64_t>(fromIp) << 16) | fromPort;
        const auto frame = reassembly.push(fh, source, buf.data() + sizeof(FrameHeader), now);
        if (frame.evicted) {
            g_udpDrop.fetch_add(1);
            es::err::logRate(reasmRate,
                "[警告] UDP 重组队列已满，最早到达的未完成帧已丢弃。"
                "下一步：检查链路丢包，或降低发射端帧率。");
        }
        if (frame.error) { invalid_packet(fh.frame_seq, frame.error); continue; }
        if (!frame.data) continue;
        ctx.fwd->send(frame.data, frame.size);
        decode_and_publish(frame.data, frame.size, fh.frame_seq, "UDP 重组帧");
    }

    tjDestroy(dec);
    std::printf("[信息] UDP 接收线程已退出。\n");
}

// ---------------------------------------------------------------------------
// 主流程
// ---------------------------------------------------------------------------
// 主流程：protocol=ether/udp/auto
// ---------------------------------------------------------------------------
static const uint8_t* ndiCropOrigin(const NdiReceive::Frame& frame, int width, int height) {
    return frame.data + static_cast<size_t>((frame.height - height) / 2) * frame.stride +
           (frame.width - width) / 2 * 4;
}

static void copyNdiCrop(const NdiReceive::Frame& frame, uint8_t* dst, int crop) {
    const int width = std::min(crop, frame.width);
    const int height = std::min(crop, frame.height);
    const int pitch = crop * 4;
    if (width != crop || height != crop)
        std::memset(dst, 0, static_cast<size_t>(pitch) * crop);
    const auto* src = ndiCropOrigin(frame, width, height);
    auto* row = dst + static_cast<size_t>((crop - height) / 2) * pitch + (crop - width) / 2 * 4;
    if (pitch == frame.stride && pitch == width * 4) {
        std::memcpy(row, src, static_cast<size_t>(pitch) * height);
        return;
    }
    for (int y = 0; y < height; ++y)
        std::memcpy(row + static_cast<size_t>(y) * pitch,
                    src + static_cast<size_t>(y) * frame.stride, static_cast<size_t>(width) * 4);
}

static int runNdiReceiver(const Config& cfg) {
    if (cfg.ndiSource.empty()) {
        std::printf("[错误] 未选择 NDI 源。请在接收页搜索并选择画面源。\n");
        return 1;
    }
    NdiReceive ndi;
    if (!ndi.open()) {
        std::printf("[错误] %s\n", ndi.error().c_str());
        return 1;
    }
    if (!ndi.connect(cfg.ndiSource)) {
        std::printf("[错误] 找不到或无法连接 NDI 源：%s。请确认源在线并刷新列表。\n", cfg.ndiSource.c_str());
        return 1;
    }
    Shm shm;
    shm.screenshots.start(screenshot::settings(configPathToWide(cfg.config_path), "receiver"), L"接收");
    if (!shm.create(cfg.crop, cfg.crop)) return 5;
    UdpForward forward;
    forward.lstr = cfg.forward_lstr;
    const bool forwarding = !cfg.forward_ip.empty() &&
        forward.init(cfg.forward_ip, cfg.forward_port, cfg.forward_obs, cfg.config_path, true);
    if (!cfg.forward_ip.empty() && !forwarding) return 8;
    auto encoder = std::unique_ptr<void, decltype(&tjDestroy)>(forwarding ? tjInitCompress() : nullptr, tjDestroy);
    if (forwarding && !encoder) {
        std::printf("[错误] 无法初始化 NDI 转发的 JPEG 编码器。下一步：关闭占用系统资源的程序后重试。\n");
        return 6;
    }
    const auto capacity = tjBufSize(cfg.crop, cfg.crop, TJSAMP_420);
    const int pitch = cfg.crop * 4;
    std::mutex mailboxMutex;
    std::condition_variable mailboxReady;
    std::condition_variable reportReady;
    std::optional<NdiReceive::Frame> pending;
    bool closing = false;
    std::atomic<unsigned> received{0};
    std::atomic<unsigned> forwarded{0};
    std::atomic<unsigned> replaced{0};
    std::thread worker;
    // At most one outstanding frame waits for the encoder. Keeping the SDK frame
    // alive lets TurboJPEG read a centered crop directly in the usual case.
    std::vector<unsigned char> jpeg(forwarding ? capacity : 0ul);
    std::vector<unsigned char> padded(forwarding ? static_cast<size_t>(pitch) * cfg.crop : 0u);
    if (forwarding) {
        try {
            worker = std::thread([&] {
                es::err::RateState encodeErrors;
                for (;;) {
                    NdiReceive::Frame frame;
                    {
                        std::unique_lock<std::mutex> lock(mailboxMutex);
                        mailboxReady.wait(lock, [&] { return closing || pending.has_value(); });
                        if (closing) break;
                        frame = *pending;
                        pending.reset();
                    }
                    const uint8_t* source;
                    int stride;
                    if (frame.width >= cfg.crop && frame.height >= cfg.crop) {
                        source = ndiCropOrigin(frame, cfg.crop, cfg.crop);
                        stride = frame.stride;
                    } else {
                        copyNdiCrop(frame, padded.data(), cfg.crop);
                        source = padded.data();
                        stride = pitch;
                    }
                    unsigned char* out = jpeg.data();
                    unsigned long len = capacity;
                    const int result = tjCompress2(encoder.get(), source, cfg.crop, stride, cfg.crop,
                        TJPF_BGRA, &out, &len, TJSAMP_420, ether_stream::jpegQuality(cfg.quality), TJFLAG_NOREALLOC);
                    ndi.release(frame);
                    if (result == 0) {
                        forward.send(out, len);
                        forwarded.fetch_add(1, std::memory_order_relaxed);
                    } else {
                        es::err::logRate(encodeErrors, "[错误] NDI 转发 JPEG 编码失败：%s",
                                         tjGetErrorStr2(encoder.get()));
                    }
                }
            });
        } catch (const std::system_error& error) {
            std::printf("[错误] 无法启动 NDI 转发线程（错误码 %d）。下一步：关闭占用系统资源的程序后重试。\n",
                        error.code().value());
            return 6;
        }
    }
    // Redirected stdout can block while NDI queues only a few video frames.
    // Sample the counters on a separate thread so reporting cannot hold up capture.
    std::thread reporter;
    try {
        reporter = std::thread([&] {
            uint64_t lastReport = now_ms();
            std::unique_lock<std::mutex> lock(mailboxMutex);
            while (!reportReady.wait_for(lock, std::chrono::seconds(2), [&] { return closing; })) {
                lock.unlock();
                const uint64_t now = now_ms();
                const double seconds = static_cast<double>(now - lastReport) / 1000.0;
                const auto count = received.exchange(0, std::memory_order_relaxed);
                const auto encoded = forwarded.exchange(0, std::memory_order_relaxed);
                const auto skipped = replaced.exchange(0, std::memory_order_relaxed);
                std::printf("[统计] fps=%.1f NDI接收=%u 转发编码=%u 转发队列替换=%u\n",
                            count / seconds, count, encoded, skipped);
                lastReport = now;
                lock.lock();
            }
        });
    } catch (const std::system_error& error) {
        std::printf("[警告] 无法启动 NDI 统计线程（错误码 %d），画面接收仍可用。\n",
                    error.code().value());
    }
    uint32_t seq = 0;
    uint64_t lastFrame = now_ms();
    bool stalled = false;
    SetConsoleCtrlHandler(ctrl_handler, TRUE);
    std::printf("[接收端] NDI 源：%s\n", cfg.ndiSource.c_str());
    while (!g_stop.load()) {
        NdiReceive::Frame frame{};
        if (ndi.capture(frame)) {
            if (frame.data && frame.width > 0 && frame.height > 0 &&
                frame.width <= frame.stride / 4 &&
                (frame.fourcc == 0x41524742 || frame.fourcc == 0x58524742)) {
                lastFrame = now_ms();
                if (stalled) std::printf("[信息] NDI 画面已恢复。\n");
                stalled = false;
                const int slot = shm.next_slot_index();
                copyNdiCrop(frame, shm_slot(shm.base, slot), cfg.crop);
                shm.publish(slot, ++seq);
                received.fetch_add(1, std::memory_order_relaxed);
                if (forwarding) {
                    std::optional<NdiReceive::Frame> stale;
                    {
                        std::lock_guard<std::mutex> lock(mailboxMutex);
                        stale = std::exchange(pending, frame);
                    }
                    mailboxReady.notify_one();
                    if (stale) {
                        ndi.release(*stale);
                        replaced.fetch_add(1, std::memory_order_relaxed);
                    }
                } else {
                    ndi.release(frame);
                }
            } else {
                ndi.release(frame);
            }
        }
        const uint64_t now = now_ms();
        if (!stalled && now - lastFrame >= 3000) {
            stalled = true;
            std::printf("[警告] NDI 已超过 3 秒未收到画面。请检查发送端与防火墙。\n");
        }
    }
    {
        std::lock_guard<std::mutex> lock(mailboxMutex);
        closing = true;
    }
    reportReady.notify_one();
    mailboxReady.notify_one();
    if (worker.joinable()) {
        worker.join();
        if (pending) ndi.release(*pending);
    }
    if (reporter.joinable()) reporter.join();
    SetConsoleCtrlHandler(ctrl_handler, FALSE);
    return 0;
}

int runReceiver(int argc, char* argv[]) {
    (void)argc; (void)argv;
    SetConsoleOutputCP(CP_UTF8);
    setvbuf(stdout, NULL, _IONBF, 0);
    {
        char* latPath = nullptr;
        size_t latLen = 0;
        _dupenv_s(&latPath, &latLen, "ETHER_LATENCY_LOG");
        if (latPath && *latPath) {
            g_latencyLog = _fsopen(latPath, "a", _SH_DENYNO);
            if (g_latencyLog) {
                std::setvbuf(g_latencyLog, nullptr, _IOFBF, 1 << 20);
            }
        }
        std::free(latPath);
    }
    Config cfg = load_config(argc, argv);
    if (cfg.fatal) {
        std::printf("[接收端] 配置不可用，已退出（退出码 1）。\n");
        return 1;
    }
    if (cfg.ndi) return runNdiReceiver(cfg);
    const bool etherOn = cfg.protocol == ProtoMode::Ether || cfg.protocol == ProtoMode::Auto;
    const bool udpOn = cfg.protocol == ProtoMode::Udp || cfg.protocol == ProtoMode::Auto;
    const char* protoName = cfg.protocol == ProtoMode::Udp ? "UDP"
                            : (cfg.protocol == ProtoMode::Auto ? "AUTO(UDP+ETHER)" : "ETHER");
    std::printf("[接收端] 配置文件：%s\n", cfg.config_path.c_str());
    std::printf("[接收端] 协议=%s  Crop=%d  %s\n",
                protoName, cfg.crop,
                cfg.protocol == ProtoMode::Udp
                    ? "封装=UDP(LSTR分片/裸JPEG)"
                    : "过滤器=ether proto 0x88b5");

    WSADATA wsaData = {};
    int wsaErr = WSAStartup(MAKEWORD(2, 2), &wsaData);
    if (wsaErr != 0) {
        es::err::winsock("WSAStartup", wsaErr,
                         "确认系统 Winsock 正常；必要时重启机器。");
        return 1;
    }

    // ---------- ETHER 初始化（protocol=ether/auto） ----------
    Npcap* np = etherOn ? &Npcap::instance() : nullptr;
    Npcap::pcap_t* pcap = nullptr;
    bool etherReady = false;
    if (np) {
        if (!np->ok()) {
            const char* why = np->error();
            if (cfg.protocol == ProtoMode::Auto) {
                std::printf("[警告] AUTO 模式：ETHER 通道不可用（Npcap 不可用：%s），"
                            "继续 UDP 接收；如需 ETHER 请安装 Npcap 并以管理员运行。\n", why);
            } else {
                es::err::log("[错误] 对象=Npcap 加载 原因=%s"
                             "（常见：未安装 Npcap / wpcap.dll 不在 System32 / 无管理员权限）。"
                             "下一步：安装 Npcap 后以管理员身份重启控制面板；运行【6 一键诊断】。",
                             why);
                WSACleanup();
                return 1;
            }
        } else {
            std::string adapter = select_adapter(*np, cfg.adapter_guid);
            if (adapter.empty()) {
                if (cfg.protocol == ProtoMode::Auto) {
                    std::printf("[警告] AUTO 模式：ETHER 通道不可用（未找到 ETHER 网卡），"
                                "继续 UDP 接收。\n");
                } else {
                    WSACleanup();
                    return 2;
                }
            } else {
                char errbuf[256] = {};
                pcap = np->open(adapter.c_str(), kSnapLen, kFlagsPromisc,
                               kReadTimeoutMs, nullptr, errbuf);
                if (!pcap) {
                    if (cfg.protocol == ProtoMode::Auto) {
                        std::printf("[警告] AUTO 模式：ETHER 通道不可用（pcap_open 失败：%s），"
                                    "继续 UDP 接收。\n", errbuf);
                    } else {
                        es::err::pcap("pcap_open(打开网卡)", errbuf,
                                      "以管理员权限运行；检查 [Receiver] adapter_guid 是否对应插着网线的网卡；"
                                      "回控制面板选【1 配置向导】重配。");
                        WSACleanup();
                        return 3;
                    }
                } else {
                    if (np->setmintocopy) {
                        if (np->setmintocopy(pcap, 0) != 0) {
                            std::printf("[警告] pcap_setmintocopy(0) 失败：%s；保持默认交付延迟，抓包不受影响。\n",
                                        np->geterr ? np->geterr(pcap) : "驱动未提供错误文本（可运行控制面板选【6 一键诊断】进一步定位）");
                        } else {
                            std::printf("[信息] pcap_setmintocopy(0) 已启用，降低抓包交付延迟。\n");
                        }
                    } else {
                        std::printf("[警告] 当前 wpcap.dll 缺少 pcap_setmintocopy 导出，"
                                    "使用默认交付延迟；抓包不受影响。\n");
                    }
                    alignas(8) unsigned char fpbuf[64] = {};
                    auto* fp = reinterpret_cast<Npcap::bpf_program*>(fpbuf);
                    bool filterOk = true;
                    if (np->compile && np->setfilter) {
                        if (np->compile(pcap, fp, kBpfFilter, 1, 0) != 0) {
                            const char* why = np->geterr ? np->geterr(pcap) : "驱动未提供错误文本（可运行控制面板选【6 一键诊断】进一步定位）";
                            if (cfg.protocol == ProtoMode::Auto) {
                                std::printf("[警告] AUTO 模式：pcap_compile 失败（%s），"
                                            "跳过 ETHER；UDP 继续接收。\n", why);
                                filterOk = false;
                            } else {
                                std::printf("[错误] pcap_compile(%s) 失败：%s。\n"
                                            "下一步：检查 Npcap 是否完整安装，必要时重装。\n",
                                            kBpfFilter, why);
                                np->close(pcap); WSACleanup(); return 4;
                            }
                        } else if (np->setfilter(pcap, fp) != 0) {
                            const char* why = np->geterr ? np->geterr(pcap) : "驱动未提供错误文本（可运行控制面板选【6 一键诊断】进一步定位）";
                            if (cfg.protocol == ProtoMode::Auto) {
                                std::printf("[警告] AUTO 模式：pcap_setfilter 失败（%s），"
                                            "跳过 ETHER；UDP 继续接收。\n", why);
                                filterOk = false;
                            } else {
                                std::printf("[错误] pcap_setfilter 失败：%s。\n"
                                            "下一步：以管理员权限重开控制面板再试；仍失败请重装 Npcap。\n",
                                            why);
                                np->close(pcap); WSACleanup(); return 4;
                            }
                        }
                    } else {
                        std::printf("[警告] wpcap.dll 缺少 pcap_compile/pcap_setfilter，过滤器可能不生效。\n");
                    }
                    if (filterOk) {
                        etherReady = true;
                    } else {
                        np->close(pcap);
                        pcap = nullptr;
                    }
                }
            }
        }
    }

    // ---------- 共享内存 / 解码器（两路共用） ----------
    Shm shm;
    shm.screenshots.start(screenshot::settings(configPathToWide(cfg.config_path), "receiver"), L"接收");
    if (!shm.create(cfg.crop, cfg.crop)) {
        if (pcap) np->close(pcap);
        WSACleanup();
        return 5;
    }
    UdpForward fwd;
    fwd.lstr = cfg.forward_lstr;
    fwd.init(cfg.forward_ip, cfg.forward_port, cfg.forward_obs, cfg.config_path);
    tjhandle dec = tjInitDecompress();
    if (!dec) {
        es::err::log("[错误] 对象=JPEG解码器 原因=turbojpeg tjInitDecompress 返回空句柄"
                     "（DLL 缺失或不兼容）。下一步：确认 third_party/libjpeg-turbo/bin 中存在 turbojpeg.dll。");
        if (pcap) np->close(pcap);
        WSACleanup();
        return 6;
    }

    // ---------- UDP 初始化与线程（protocol=udp/auto） ----------
    ether_stream::UdpReceiver udpSock;
    UdpThreadCtx udpCtx;
    std::thread udpThread;
    bool udpReady = false;
    if (udpOn) {
        if (!udpSock.open(cfg.listen_port, cfg.config_path.c_str())) {
            if (cfg.protocol == ProtoMode::Auto) {
                std::printf("[警告] AUTO 模式：UDP 端口 %u 绑定失败，继续 ETHER。"
                            "若要用 UDP，请关闭占用该端口的程序，或改 [Receiver] listen_port 后重启两端。\n",
                            cfg.listen_port);
            } else {
                tjDestroy(dec);
                if (pcap) np->close(pcap);
                WSACleanup();
                return 8;
            }
        } else {
            udpReady = true;
            udpCtx.sock = &udpSock;
            udpCtx.shm = &shm;
            udpCtx.fwd = &fwd;
            udpCtx.configPath = cfg.config_path;
            udpCtx.cfg = &cfg;
            std::printf("[信息] UDP 监听=%u；防火墙需放行 UDP %u。\n",
                        cfg.listen_port, cfg.listen_port);
            udpThread = std::thread(udpThreadMain, std::ref(udpCtx));
        }
    }
    // AUTO 两路都起不来时明确退出，避免“程序在跑但没有接收通道”。
    if (!etherReady && !udpReady) {
        std::printf("[错误] AUTO 模式：UDP 与 ETHER 都未就绪，无法接收。"
                    "下一步：安装 Npcap 并以管理员运行，或改 protocol=udp 并检查端口占用/防火墙。\n");
        tjDestroy(dec);
        if (pcap) np->close(pcap);
        WSACleanup();
        return 9;
    }

    // ---------- ETHER 循环变量 ----------
    FrameReassembly reassembly;
    std::atomic<uint64_t> frames{0}, packets{0}, drop_timeout{0}, decode_err{0};
    uint64_t last_frames = 0, last_udpFrames = 0;
    uint64_t prevDecodeUs = 0, prevDecodeCnt = 0;
    uint64_t prevPublishUs = 0, prevPublishCnt = 0;
    uint64_t prevUdpDecodeUs = 0, prevUdpDecodeCnt = 0;
    uint64_t prevUdpPublishUs = 0, prevUdpPublishCnt = 0;
    auto last_stat = std::chrono::steady_clock::now();
    auto last_frame_at = last_stat;
    uint64_t packets_at_last_frame = 0;
    std::atomic<uint64_t> invalid_packets{0};
    bool noFrameHintShown = false;
    auto cleanup_stale = [&](uint64_t now) {
        reassembly.expire(now, [&](uint32_t seq) {
            drop_timeout.fetch_add(1, std::memory_order_relaxed);
            es::err::logRate(g_reasmRate,
                "[警告] ETHER 帧序号=%u 分片未在 %llu 毫秒内收齐，已丢弃。"
                "下一步：检查直连网线和两端的巨型帧设置。",
                seq, static_cast<unsigned long long>(FrameReassembly::kTimeoutMs));
        });
    };
    auto invalid_packet = [&](uint32_t seq, const char* reason) {
        const auto total = invalid_packets.fetch_add(1, std::memory_order_relaxed) + 1;
        es::err::logRate(g_invalidRate,
            "[警告] 帧序号=%u 收到非法包，原因=%s（累计非法包=%llu）。"
            "下一步：确认收发两端使用同一协议版本、crop 一致、无其他程序占用该 EtherType。",
            seq, reason, static_cast<unsigned long long>(total));
    };

    SetConsoleCtrlHandler(ctrl_handler, TRUE);
    std::printf("[接收端] 开始接收（%s），Ctrl+C 退出。\n", protoName);
    bool fatal = false;

    // 统一统计输出：UDP-only 与 ETHER 循环共用，避免 UDP 模式无统计。
    auto printStats = [&]() {
        auto now = std::chrono::steady_clock::now();
        uint64_t elapsed_ms = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(now - last_stat).count());
        if (elapsed_ms < kStatsIntervalMs) return;
        double sec = static_cast<double>(elapsed_ms) / 1000.0;
        const auto etherFrames = frames.load(std::memory_order_relaxed);
        const auto etherPackets = packets.load(std::memory_order_relaxed);
        const auto udpFrames = g_udpFrames.load();
        const auto udpPackets = g_udpPackets.load();
        const auto udpTimeouts = g_udpTimeout.load();
        const bool gotFrame = etherFrames != last_frames || udpFrames != last_udpFrames;
        double fps = (static_cast<double>(etherFrames - last_frames)
                      + static_cast<double>(udpFrames - last_udpFrames)) / sec;
        uint64_t dUs = g_decodeStat.us.load(), dCnt = g_decodeStat.cnt.load();
        uint64_t pUs = g_publishStat.us.load(), pCnt = g_publishStat.cnt.load();
        uint64_t dMaxUs = g_decodeStat.maxUs.exchange(0);
        uint64_t pMaxUs = g_publishStat.maxUs.exchange(0);
        // UDP 延迟与 ETHER 口径一致：完整帧到达 -> 解码完成 -> 共享内存发布。
        uint64_t udUs = g_udpDecodeStat.us.load(), udCnt = g_udpDecodeStat.cnt.load();
        uint64_t upUs = g_udpPublishStat.us.load(), upCnt = g_udpPublishStat.cnt.load();
        uint64_t udAvgUs = udCnt > prevUdpDecodeCnt ? (udUs - prevUdpDecodeUs) / (udCnt - prevUdpDecodeCnt) : 0;
        uint64_t upAvgUs = upCnt > prevUdpPublishCnt ? (upUs - prevUdpPublishUs) / (upCnt - prevUdpPublishCnt) : 0;
        uint64_t udMaxUs = g_udpDecodeStat.maxUs.exchange(0);
        uint64_t upMaxUs = g_udpPublishStat.maxUs.exchange(0);
        const auto decoded = (dCnt - prevDecodeCnt) + (udCnt - prevUdpDecodeCnt);
        const auto published = (pCnt - prevPublishCnt) + (upCnt - prevUdpPublishCnt);
        const auto decodeAvg = decoded ? ((dUs - prevDecodeUs) + (udUs - prevUdpDecodeUs)) / decoded : 0;
        const auto publishAvg = published ? ((pUs - prevPublishUs) + (upUs - prevUdpPublishUs)) / published : 0;
        std::printf("[统计] fps=%.1f  完整帧=%llu(其中UDP %llu)  收包=%llu(其中UDP %llu)  "
                    "丢弃/超时=%llu  解码失败=%llu  非法包=%llu  到达→解码=%lluus(最大值%lluus)  "
                    "解码→发布=%lluus(最大值%lluus)\n",
                    fps,
                    static_cast<unsigned long long>(etherFrames + udpFrames),
                    static_cast<unsigned long long>(udpFrames),
                    static_cast<unsigned long long>(etherPackets + udpPackets),
                    static_cast<unsigned long long>(udpPackets),
                    static_cast<unsigned long long>(drop_timeout.load(std::memory_order_relaxed) +
                                                    g_udpDrop.load() + udpTimeouts),
                    static_cast<unsigned long long>(decode_err.load(std::memory_order_relaxed) +
                                                    g_udpDecodeErr.load()),
                    static_cast<unsigned long long>(invalid_packets.load(std::memory_order_relaxed) +
                                                    g_udpInvalid.load()),
                    static_cast<unsigned long long>(decodeAvg),
                    static_cast<unsigned long long>(std::max(dMaxUs, udMaxUs)),
                    static_cast<unsigned long long>(publishAvg),
                    static_cast<unsigned long long>(std::max(pMaxUs, upMaxUs)));
        if (udpOn) {
            std::printf("[统计UDP] 收包=%llu  完整帧=%llu(其中裸JPEG %llu)  丢弃=%llu  "
                        "解码失败=%llu  非法包=%llu  重组超时=%llu  "
                        "完整帧→解码=%lluus(最大%lluus)  解码→发布=%lluus(最大%lluus)\n",
                        static_cast<unsigned long long>(udpPackets),
                        static_cast<unsigned long long>(udpFrames),
                        static_cast<unsigned long long>(g_udpRawFrames.load()),
                        static_cast<unsigned long long>(g_udpDrop.load()),
                        static_cast<unsigned long long>(g_udpDecodeErr.load()),
                        static_cast<unsigned long long>(g_udpInvalid.load()),
                        static_cast<unsigned long long>(udpTimeouts),
                        static_cast<unsigned long long>(udAvgUs),
                        static_cast<unsigned long long>(udMaxUs),
                        static_cast<unsigned long long>(upAvgUs),
                        static_cast<unsigned long long>(upMaxUs));
        }
        last_stat = now;
        last_frames = etherFrames;
        last_udpFrames = udpFrames;
        prevDecodeUs = dUs; prevDecodeCnt = dCnt;
        prevPublishUs = pUs; prevPublishCnt = pCnt;
        prevUdpDecodeUs = udUs; prevUdpDecodeCnt = udCnt;
        prevUdpPublishUs = upUs; prevUdpPublishCnt = upCnt;

        if (gotFrame) {
            if (noFrameHintShown) std::printf("[信息] 已恢复接收画面。\n");
            noFrameHintShown = false;
            last_frame_at = now;
            packets_at_last_frame = etherPackets + udpPackets;
        } else if (!noFrameHintShown && now - last_frame_at >= std::chrono::milliseconds(kNoFrameHintMs)) {
            noFrameHintShown = true;
            if (etherPackets + udpPackets != packets_at_last_frame) {
                std::printf("[提示] 已收到网络数据，但没有新的完整画面。"
                            "下一步：查看前面的丢片或解码提示，确认两端裁剪尺寸一致。\n");
            } else if (udpReady && etherReady) {
                std::printf("[提示] UDP 端口 %u 和 ETHER 网卡均未收到新的画面数据。"
                            "下一步：确认发射端正在运行且画面有变化；对照发射端的连接方式检查对应地址。\n",
                            static_cast<unsigned>(cfg.listen_port));
            } else if (udpReady) {
                std::printf("[提示] UDP 端口 %u 未收到新的画面数据。"
                            "下一步：确认发射端画面有变化，目标 IPv4 是本机地址，且端口一致并已放行。\n",
                            static_cast<unsigned>(cfg.listen_port));
            } else {
                std::printf("[提示] ETHER 网卡未收到新的画面数据。"
                            "下一步：确认发射端画面有变化，已填写本机直连网卡的 MAC，且两端选择了直连网卡。\n");
            }
        }
    };

    // 日志文件或管道写入可能阻塞，ETHER 收包线程不承担定时统计输出。
    auto runStats = [&] {
        while (!g_stop.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (!g_stop.load()) printStats();
        }
    };
    std::thread statsThread;
    if (etherReady) statsThread = std::thread(runStats);
    else runStats();
    while (etherReady && !g_stop.load()) {
        Npcap::pkthdr* hdr = nullptr;
        const unsigned char* data = nullptr;
        int r = np->next_ex(pcap, &hdr, &data);
        const uint64_t now = now_ms();
        cleanup_stale(now);

        if (r == 1) {
            if (!hdr || !data || hdr->caplen < 14 + sizeof(FrameHeader)) {
                invalid_packet(0, "包长不足（<34 字节）"); continue;
            }
            uint16_t ethertype = static_cast<uint16_t>((data[12] << 8) | data[13]);
            if (ethertype != kEtherType) {
                invalid_packet(0, "EtherType 不匹配"); continue;
            }

            FrameHeader fh{};
            std::memcpy(&fh, data + 14, sizeof(fh));
            if (fh.magic != kFrameMagic) {
                invalid_packet(fh.frame_seq, "帧头 magic 不符"); continue;
            }
            constexpr size_t overhead = 14 + sizeof(FrameHeader);
            if (fh.payload_size > hdr->caplen - overhead) {
                invalid_packet(fh.frame_seq, "实际捕获长度小于声明长度"); continue;
            }
            packets.fetch_add(1, std::memory_order_relaxed);

            // ETHER 帧头中的源 MAC 和帧序号共同标识一帧。
            uint64_t source = 0;
            std::memcpy(&source, data + 6, 6);
            const auto tLastFrag = std::chrono::steady_clock::now();
            const auto frame = reassembly.push(fh, source, data + overhead, now);
            if (frame.evicted) {
                drop_timeout.fetch_add(1, std::memory_order_relaxed);
                es::err::logRate(g_reasmRate,
                    "[警告] ETHER 重组队列已满，最早到达的未完成帧已丢弃。"
                    "下一步：检查链路丢包，或降低发射端帧率。");
            }
            if (frame.error) { invalid_packet(fh.frame_seq, frame.error); continue; }
            if (frame.data) {
                const uint32_t got_seq = fh.frame_seq;
                fwd.send(frame.data, frame.size);

                int jw = 0, jh = 0, js = 0, jc = 0;
                unsigned long header_size = static_cast<unsigned long>(frame.size);
                if (tjDecompressHeader3(dec, frame.data, header_size,
                                        &jw, &jh, &js, &jc) != 0) {
                    decode_err.fetch_add(1, std::memory_order_relaxed);
                    es::err::logRate(g_dimRate,
                        "[错误] 帧序号=%u JPEG 头读取失败：%s，已跳过。"
                        "下一步：确认发送端 JPEG 数据完整、两端 turbojpeg 版本一致。",
                        got_seq, tjGetErrorStr2(dec));
                    continue;
                }
                if (jw != shm.width || jh != shm.height) {
                    decode_err.fetch_add(1, std::memory_order_relaxed);
                    es::err::logRate(g_dimRate,
                        "[错误] 帧序号=%u 尺寸不符：期望=%dx%d（共享内存/crop） 实际=%dx%d（JPEG头），已跳过。"
                        "原因：收发两端 crop 不一致。下一步：把两端 config.ini [Sender] crop 改为相同值后重启。",
                        got_seq, shm.width, shm.height, jw, jh);
                    continue;
                }
                // 与 UDP 线程共享 SHM：取槽+解码+发布同一临界区。
                std::lock_guard<std::mutex> lock(shm.decodeMtx);
                int nextSlot = shm.next_slot_index();
                if (nextSlot < 0) {
                    decode_err.fetch_add(1, std::memory_order_relaxed);
                    es::err::logRate(g_decodeRate,
                        "[错误] 帧序号=%u 无法取得共享内存槽位，已跳过。"
                        "下一步：检查共享内存是否已初始化。", got_seq);
                    continue;
                }
                unsigned char* slot = shm_slot(shm.base, nextSlot);
                unsigned long jpeg_size = static_cast<unsigned long>(frame.size);
                int rc = tjDecompress2(dec, frame.data, jpeg_size, slot,
                                       shm.width, shm.width * 4, shm.height,
                                       TJPF_BGRA, 0);
                if (rc != 0) {
                    decode_err.fetch_add(1, std::memory_order_relaxed);
                    es::err::logRate(g_decodeRate,
                        "[错误] 帧序号=%u JPEG 解码失败：%s（期望=%dx%d），已跳过。"
                        "下一步：确认 JPEG 数据完整、两端 crop 一致。",
                        got_seq, tjGetErrorStr2(dec), shm.width, shm.height);
                    continue;
                }
                const auto tDecoded = std::chrono::steady_clock::now();
                addLatency(g_decodeStat, static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::microseconds>(tDecoded - tLastFrag).count()));
                shm.publish(nextSlot, got_seq);
                addLatency(g_publishStat, static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now() - tDecoded).count()));
                if (g_latencyLog) {
                    const uint64_t pubUs = static_cast<uint64_t>(
                        std::chrono::duration_cast<std::chrono::microseconds>(
                            std::chrono::steady_clock::now().time_since_epoch()).count());
                    std::fprintf(g_latencyLog, "R,%u,%llu\n",
                                 static_cast<unsigned>(got_seq),
                                 static_cast<unsigned long long>(pubUs));
                    std::fflush(g_latencyLog);
                }
                frames.fetch_add(1, std::memory_order_relaxed);
            }
        } else if (r != 0) {
            const char* e = np->geterr ? np->geterr(pcap) : "驱动未提供错误文本（可运行控制面板选【6 一键诊断】进一步定位）";
            es::err::pcap("pcap_next_ex(抓包)", e,
                          "回控制面板选【6 一键诊断】检查网卡/驱动；必要时选【1 配置向导】重配。");
            fatal = true;
            break;
        }

    }

    // 退出：先置停止标志，使 UDP 线程 recv 超时（<=200ms）后退出；再 join。
    g_stop.store(true);
    if (statsThread.joinable()) statsThread.join();
    if (udpThread.joinable()) udpThread.join();
    tjDestroy(dec);
    if (pcap) np->close(pcap);
    SetConsoleCtrlHandler(ctrl_handler, FALSE);
    WSACleanup();
    std::printf("[接收端] 已退出。累计完整帧=%llu 收包=%llu 丢弃/超时=%llu"
                " UDP完整帧=%llu UDP收包=%llu\n",
                static_cast<unsigned long long>(frames.load()),
                static_cast<unsigned long long>(packets.load()),
                static_cast<unsigned long long>(drop_timeout.load()),
                static_cast<unsigned long long>(g_udpFrames.load()),
                static_cast<unsigned long long>(g_udpPackets.load()));
    return fatal ? 7 : 0;
}

// ---------------------------------------------------------------------------
// 编译：在项目根目录运行 build.bat
// 运行：LanStream.exe --engine receiver --config <ini>（默认 exe 上级目录 config.ini）
// ---------------------------------------------------------------------------

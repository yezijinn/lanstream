#include "../common/jpeg_quality.h"
// ether_stream/sender/sender.cpp
// 用途：DXGI Desktop Duplication 抓屏 → 中心裁剪 → JPEG → 原始以太网帧推流。
// 入口：runSender（单 exe 由 wWinMain 按 --engine sender 分派）；旧控制台 argv[1] 仍兼容。
// 依赖：d3d11/dxgi、libjpeg-turbo(turbojpeg)、wpcap.dll(Npcap 动态加载)、ws2_32/iphlpapi。
// 配置节：[Sender] protocol/port/adapter_guid/target_ip/target_mac/crop/fps/quality/max_payload。

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define _WIN32_WINNT 0x0A00

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <shellapi.h>
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "iphlpapi.lib")

#include <d3d11.h>
#include "ndi_readback.h"
#include "jpeg_bands.h"
#include "ndi_copy.h"
#include "ndi_copy_queue.h"
#include "mapped_readback.h"
#include "readback_cache.h"
#include "readback_event.h"
#include "jpeg_repeat.h"
#include "dxgi_merge_guard.h"
#include "dxjp_cadence.h"
#include "dxjp_batch.h"
#include "dxjp_vectors.h"
#include "../common/capture_counters.h"
#include "ndi_monitor_capture.h"
#include "../common/shared_surface.h"
#include <dxgi.h>
#include <dxgi1_2.h>
#include <dxgi1_5.h>
#include "capture_cpu.h"
#include <wrl/client.h>
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "dxguid.lib")

#include <turbojpeg.h>

#include "..\common\protocol.h"
#include "..\common\npcap_loader.h"
#include "..\common\errors.h"
#include "..\common\udp_socket.h"
#include "..\common\ini_reader.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <climits>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <queue>
#include <share.h>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using Microsoft::WRL::ComPtr;

#include "ndi_sender.h"
#include "ndi_worker_probe.h"
#include "../automation/ndi_io_sample.h"
#include "ndi_pair_avx2.h"
#include "ndi_uyvy.h"
#include "gpu_boost.h"
#include "capture_timer.h"
#include "spare_core.h"
#include "flip_hint.h"
#include "refresh_cpu.h"
#include "high_refresh_profile.h"
#include <climits>
#include "../common/screenshot.h"

namespace {

constexpr int kMaxFragCount = 4096;         // 单帧最大分片数；与接收端上限一致
constexpr size_t kMaxFrameBytes = 8u * 1024u * 1024u; // 单帧上限 8MB；与接收端一致


constexpr double kStatsIntervalMs = 2000.0; // 统计打印间隔，单位毫秒
constexpr int kCropMin = 16;                // 裁剪最小边长，单位像素；过小无意义
constexpr int kCropMax = 4096;              // 裁剪最大边长，单位像素；受 staging 纹理限制
constexpr int kFpsMax = 1000;               // 帧率上限，单位帧/秒；防止定时溢出
constexpr int kMaxPayloadMin = 64;          // 单分片载荷下限，单位字节
constexpr int kMaxPayloadMax = 9000;        // 单分片载荷上限，单位字节；常规 MTU 需 ≤1472
constexpr size_t kUdpRawMax = 60000;        // UDP 单包裸 JPEG 上限，单位字节；留 5507B 余量到 65507

inline uint64_t steadyMs() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
}

inline uint64_t steadyUs() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
}

// 延迟测试专用：设置 ETHER_LATENCY_LOG 后，每帧记录采集 QPC 时间。
// 不影响正常启动；同一台机器上可与接收端 publish QPC 直接相减。
static FILE* g_latencyLog = nullptr;
static FILE* g_dxjpTiming = nullptr; // Optional, one writer, microseconds on the same steady clock.

// DXGI_ERROR_SESSION_DISCONNECTED（RDP 会话断开）；旧 SDK 头文件可能未定义。
constexpr HRESULT kDxgiSessionDisconnected = static_cast<HRESULT>(0x887A0028u);

struct FgWindowInfo {
    std::wstring title;
    DWORD pid = 0;
    RECT rect{};
    bool fullscreen = false;
};

FgWindowInfo getForegroundInfo() {
    FgWindowInfo info;
    HWND hwnd = ::GetForegroundWindow();
    if (!hwnd) return info;
    ::GetWindowThreadProcessId(hwnd, &info.pid);
    int len = ::GetWindowTextLengthW(hwnd);
    if (len > 0) {
        // GetWindowTextLengthW 不含结尾 NUL；GetWindowTextW 最多写 nMaxCount 个字符（含 NUL）。
        // 必须预留 len+1，写完后再缩回 len，否则末字符 NUL 越界写。
        info.title.resize(static_cast<size_t>(len) + 1);
        ::GetWindowTextW(hwnd, &info.title[0], static_cast<int>(info.title.size()));
        info.title.resize(static_cast<size_t>(len));
    }
    ::GetWindowRect(hwnd, &info.rect);
    HMONITOR mon = ::MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (mon && ::GetMonitorInfoW(mon, &mi)) {
        const RECT& r = mi.rcMonitor;
        info.fullscreen = info.rect.left <= r.left + 2 && info.rect.top <= r.top + 2
            && info.rect.right >= r.right - 2 && info.rect.bottom >= r.bottom - 2;
    }
    return info;
}

// 16x16 网格采样，不做全帧扫描；全部采样点亮度≤10 才判定为黑帧。
inline bool isBlackSample(const uint8_t* bgra, int w, int h, int pitch) {
    if (!bgra || w <= 0 || h <= 0 || pitch <= 0) return false;
    constexpr int kGrid = 16;
    for (int gy = 0; gy < kGrid; ++gy) {
        int y = (h - 1) * gy / (kGrid - 1);
        const uint8_t* row = bgra + static_cast<size_t>(y) * pitch;
        for (int gx = 0; gx < kGrid; ++gx) {
            int x = (w - 1) * gx / (kGrid - 1);
            const uint8_t* p = row + static_cast<size_t>(x) * 4;
            int v = std::max({static_cast<int>(p[0]), static_cast<int>(p[1]),
                              static_cast<int>(p[2])});
            if (v > 10) return false;
        }
    }
    return true;
}

class FatalError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

void logLine(const char* fmt, ...);

struct Config {
    std::string adapterGuid;
    std::string targetIp;
    std::string targetMac;
    std::string protocol = ether_stream::kProtocolEther;  // ether|udp，缺省 ether
    uint16_t    port = ether_stream::kDefaultPort;        // UDP 目标端口
    int crop = 640;
    int fps = 240;
    int quality = 100;
    uint32_t maxPayload = ether_stream::kDefaultMaxPayload;
    bool udpRaw = false;  // true=UDP 单包裸 JPEG（兼容 OBS/OBS）；false=LSTR 分片
    size_t udpRawLimit = 0;  // 非零时只发送符合上限的裸 JPEG
    bool udpRawChunked = false;
    bool udpDxjp = false;
    bool jpegDetail = false;
    unsigned dxjpPayload=1200;
    bool dxjpBatch=false;
    bool jpegRestart=false;
    bool ndiReadbackPoll=false, ndiAdaptiveReadback=false, ndiReadbackPrefetch=false, captureCopyQueue=false, captureCopyOverlap=false, captureCadence=false;
    int captureMode=0;
    HWND captureWindow=nullptr;
    DWORD capturePid=0;
    int ndiTexture=0;
    bool ndiFilter=false, ndiPair=false, ndiCaptureWake=false, ndiAutoWake=false, ndiWorkerWake=false;
    bool reuseJpeg=false;
    bool dxgiMergeGuard=false, dxgiPointerPredict=false;
    bool mappedReadback=false, gpuEvent=false, wgcCropPool=false;
    bool jpegHandoff=false;
    bool dxjpScreenWgc=false, dxgiFineTimer=false;
    bool dxgiFence=false, dxgiEarlyRelease=false;
    bool dxgiInlineSubmit=false, dxgiPerfCores=false, dxgiGpuYield=false, dxgiSpareCore=false;
    bool gpuFlush=false, gpuBoost=false, captureTrace=false, fingerprint=false, fastWake=false, verifyInput=false;
    bool ndi = false;
    std::string ndiName = "LanStream";
    bool isUdp() const { return protocol == ether_stream::kProtocolUdp; }
};

std::string toUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n - 1 : 0), '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &s[0], n, nullptr, nullptr);
    return s;
}

std::wstring toWide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(static_cast<size_t>(n > 0 ? n - 1 : 0), L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n);
    return w;
}

std::wstring exeDirW() {
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring p(path);
    size_t pos = p.find_last_of(L"\\/");
    return pos == std::wstring::npos ? L".\\" : p.substr(0, pos + 1);
}

// 实际使用的配置路径（argv[1] 或 exe 同目录），供下游错误信息显示，避免误报 bin/config.ini。
static std::wstring g_configPathW;
// 引擎模式配置覆盖（GUI 自派生传入绝对路径；宽字符原样保留，路径含中文/空格也能正确定位）。
static std::wstring g_engineConfigOverrideW;
std::wstring exeDirW(); // 前向声明

Config loadConfig() {
    std::wstring path = exeDirW() + L"config.ini";
    // 用宽字符命令行解析，避免 CRT 把中文路径按 ANSI/UTF-8 误解码。
    int wargc = 0;
    LPWSTR* wargv = ::CommandLineToArgvW(::GetCommandLineW(), &wargc);
    if (!g_engineConfigOverrideW.empty()) path = g_engineConfigOverrideW;
    else if (wargv && wargc > 1 && wargv[1] && wargv[1][0]) {
        std::vector<wchar_t> full(32768);
        std::wstring raw = wargv[1];
        DWORD n = ::GetFullPathNameW(raw.c_str(), static_cast<DWORD>(full.size()), full.data(), nullptr);
        if (n > 0 && n < full.size()) path.assign(full.data(), n);
        else path = raw;
    }
    if (wargv) ::LocalFree(wargv);
    g_configPathW = path;
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        char range[64];
        snprintf(range, sizeof(range), "文件须存在且为 GBK/ANSI 或 UTF-8 无 BOM/BOM ini");
        es::err::config(path, "Sender", "config.ini", "文件不存在", range,
                        "回控制面板选【1 配置向导】生成 config.ini，或确认启动参数指向正确的 ini 文件。");
        throw FatalError("找不到配置文件：" + es::err::wideToUtf8(path));
    }

    // BOM 容错：UTF-8 BOM（记事本常见）必须正确解析，禁止读空键后静默回退默认协议。
    // UTF-16 BOM 明确报错退出（编码不被支持），不静默改配置。
    std::string pathUtf8 = es::err::wideToUtf8(path);
    IniReader ini(pathUtf8);
    if (!ini.loaded()) {
        es::err::config(path, "Sender", "config.ini", "无法读取",
                        ini.error().c_str(), "确认文件未被占用且有读取权限。");
        throw FatalError("无法读取配置文件：" + pathUtf8);
    }
    if (ini.hasUtf16Bom()) {
        es::err::config(path, "Sender", "config.ini", "UTF-16 BOM",
                        "仅支持 GBK/ANSI 或 UTF-8（含 BOM）ini",
                        "请用控制面板【1 配置向导】另存为 ANSI/GBK 或 UTF-8 无 BOM 后重试。");
        throw FatalError("配置文件编码不被支持（UTF-16 BOM）：" + pathUtf8);
    }

    auto getStr = [&](std::initializer_list<const wchar_t*> keys) -> std::string {
        for (const wchar_t* key : keys) {
            std::string s = ini.get("Sender", es::err::wideToUtf8(key).c_str(), "");
            size_t a = s.find_first_not_of(" \t\r\n");
            if (a == std::string::npos) continue;
            size_t b = s.find_last_not_of(" \t\r\n");
            return s.substr(a, b - a + 1);
        }
        return {};
    };
    auto getInt = [&](std::initializer_list<const wchar_t*> keys, int def) -> int {
        for (const wchar_t* key : keys) {
            std::string s = getStr({key});
            if (s.empty()) continue;
            errno = 0;
            char* end = nullptr;
            long long v = std::strtoll(s.c_str(), &end, 10);
            const bool bad = (end == s.c_str()) || (end && *end != '\0') ||
                             errno == ERANGE || v < 0 || v > INT_MAX;
            if (bad) {
                std::string keyName = es::err::wideToUtf8(key);
                es::err::config(path, "Sender", keyName.c_str(), s.c_str(),
                                "非负整数（例如 640）",
                                "改回整数，或运行控制面板选【1 配置向导】重新生成。");
                return def;
            }
            return static_cast<int>(v);
        }
        return def;
    };

    Config c;
    c.adapterGuid = getStr({L"adapter_guid", L"AdapterGuid"});
    c.targetIp = getStr({L"target_ip", L"TargetIp"});
    c.targetMac = getStr({L"target_mac", L"TargetMac"});
    // protocol 缺省 ether：旧 config 无此项仍按 ETHER 工作，不回归。
    std::string proto = getStr({L"protocol", L"Protocol"});
    for (char& ch : proto) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (!proto.empty()) c.protocol = proto;
    if (c.protocol != ether_stream::kProtocolEther &&
        c.protocol != ether_stream::kProtocolUdp) {
        es::err::config(path, "Sender", "protocol", proto.c_str(),
                        "ether|udp（留空=ether）",
                        "回控制面板【1 配置向导】重选连接方式；或直接改 config.ini。");
        c.protocol = ether_stream::kProtocolEther;
    }
    int port = getInt({L"port", L"Port"}, static_cast<int>(ether_stream::kDefaultPort));
    if (port < 1 || port > 65535) {
        char cur[32], range[64];
        snprintf(cur, sizeof(cur), "%d", port);
        snprintf(range, sizeof(range), "1..65535，默认 %u",
                 static_cast<unsigned>(ether_stream::kDefaultPort));
        es::err::config(path, "Sender", "port", cur, range,
                        "回控制面板【1 配置向导】重填，或直接编辑 config.ini [Sender] port。");
        port = ether_stream::kDefaultPort;
    }
    c.port = static_cast<uint16_t>(port);

    // UDP 裸 JPEG：默认关，保持已验证的 LSTR 分片行为；向导默认写 0，
    // 需要 OBS / OBS 接收时可改 1。JPEG>60000B 时仍自动回退分片。
    int udpRaw = getInt({L"udp_raw", L"UdpRaw"}, 0);
    if (udpRaw != 0 && udpRaw != 1) {
        char cur[32];
        snprintf(cur, sizeof(cur), "%d", udpRaw);
        es::err::config(path, "Sender", "udp_raw", cur, "0|1（0=分片，1=裸 JPEG）",
                        "回控制面板【1 配置向导】重填；或改 config.ini [Sender] udp_raw。");
        udpRaw = 0;
    }
    c.udpRaw = (udpRaw == 1);
    c.udpRawChunked = getInt({L"udp_raw_chunked"}, 0) == 1;
    c.udpDxjp = getInt({L"udp_dxjp"}, 0) == 1;
    c.fastWake = getInt({L"fast_wake"}, GetEnvironmentVariableW(L"ETHER_FAST_WAKE",nullptr,0)?1:0)==1;
    c.captureTrace = getInt({L"capture_trace"},0)==1;
    c.fingerprint = c.captureTrace && getInt({L"trace_fingerprint"},0)==1;
    c.verifyInput = c.captureTrace && getInt({L"verify_input"},0)==1;
    c.gpuBoost = getInt({L"gpu_boost"},0)==1;
    c.gpuFlush = getInt({L"gpu_flush"},GetEnvironmentVariableW(L"ETHER_GPU_FLUSH",nullptr,0) ? 1 : 0)!=0;
    c.jpegDetail = getInt({L"jpeg_detail"},0)==1;
    c.jpegRestart = getInt({L"jpeg_restart"},0)==1;
    c.dxjpPayload = getInt({L"dxjp_payload"},1200)==1400?1400u:1200u;
    c.ndi = getInt({L"ndi"}, 0) == 1;
    c.dxjpBatch = !c.ndi && c.isUdp() && c.udpDxjp && getInt({L"dxjp_batch"},0)==1;
    c.captureMode = getInt({L"capture_mode"},
        c.ndi && GetEnvironmentVariableW(L"LANSTREAM_WGC",nullptr,0) ? 1 : 0);
    if(c.captureMode==3 || c.captureMode==4) {
        c.captureWindow=static_cast<HWND>(LongToHandle(getInt({L"capture_window"},0)));
        c.capturePid=DWORD(getInt({L"capture_pid"},0));
        if(!c.captureWindow || !c.capturePid) throw FatalError("窗口采集需要指定窗口和进程，请重新选择。");
    } else {
        if(!getStr({L"capture_window"}).empty() || !getStr({L"capture_pid"}).empty())
            throw FatalError("指定窗口时需同时设置 capture_mode=3 或 4。");
        if(c.captureMode!=1) c.captureMode=0;
    }
    // A GUI preference for the phone protocol only. Explicit window and
    // shared-surface targets must never broaden to monitor capture.
    c.dxjpScreenWgc = !c.ndi && c.isUdp() && c.udpDxjp && c.captureMode==0 &&
        getInt({L"dxjp_screen_wgc"},0)==1;
    if (c.dxjpScreenWgc) c.captureMode=1;
    c.ndiAutoWake = c.ndi && getInt({L"ndi_auto_wake"}, 1) == 1;
    if(c.ndiAutoWake)c.fastWake=getInt({L"fast_wake"},1)==1;
    c.ndiFilter = c.ndi && getInt({L"ndi_filter"}, 0) == 1;
    c.ndiReadbackPoll = c.ndi && getInt({L"ndi_readback_poll"}, 0) == 1;
    const bool dxjpCopy = !c.ndi && c.isUdp() && c.udpDxjp && getInt({L"dxjp_copy_overlap"},0)==1;
    c.dxgiFineTimer = !c.ndi && c.isUdp() && c.udpDxjp && getInt({L"dxgi_fine_timer"},0)==1;
    if (c.dxgiFineTimer && (c.captureMode!=0 || dxjpCopy))
        throw FatalError("DXGI 高刷只支持常规桌面采集。请关闭独立复制，或切回常规 DXGI。");
    if (c.dxjpScreenWgc && (dxjpCopy || getInt({L"dxjp_mapped_readback"},0)==1 ||
        getInt({L"dxgi_fence"},0)==1 || getInt({L"dxgi_early_release"},0)==1 ||
        getInt({L"dxgi_perf_cores"},0)==1 || getInt({L"dxgi_gpu_yield"},0)==1 ||
        getInt({L"dxgi_merge_guard"},0)==1 || getInt({L"dxgi_pointer_predict"},0)==1))
        throw FatalError("WGC 与当前 DXGI 高级选项冲突。请在运行页切回 DXGI 再开始。");
    c.mappedReadback = getInt({L"dxjp_mapped_readback"},0)==1;
    if (c.mappedReadback && (c.captureMode!=0 || c.ndi || !c.isUdp() || !c.udpDxjp || dxjpCopy))
        throw FatalError("映射读回仅支持常规 DXGI 专用 UDP，请关闭独立复制后再试。");
    c.wgcCropPool = c.dxjpScreenWgc || getInt({L"wgc_crop_pool"},0)==1;
    if (c.wgcCropPool && c.captureMode!=1 && c.captureMode!=3)
        throw FatalError("缩小帧池需要 WGC 采集。请选屏幕或指定窗口模式，或关闭 wgc_crop_pool。");
    c.gpuEvent = c.dxgiFineTimer || c.dxjpScreenWgc || getInt({L"dxjp_gpu_event"},0)==1;
    if (c.gpuEvent && (c.ndi || !c.isUdp() || !c.udpDxjp || dxjpCopy || c.captureMode==4))
        throw FatalError("GPU 事件等待仅适用于专用 UDP 的桌面或窗口采集。请关闭独立复制和共享画面后重试。");
    if (c.gpuEvent) c.gpuFlush = true;
    c.dxgiFence = getInt({L"dxgi_fence"},0)==1;
    c.dxgiEarlyRelease = getInt({L"dxgi_early_release"},0)==1;
    if ((c.dxgiFence || c.dxgiEarlyRelease) && (!c.gpuEvent || c.captureMode!=0 || c.mappedReadback))
        throw FatalError("栅栏或提前归还需要 DXGI 桌面和 GPU 事件。请关闭映射读回后重试。");
    c.dxgiPerfCores = getInt({L"dxgi_perf_cores"},0)==1;
    c.dxgiGpuYield = getInt({L"dxgi_gpu_yield"},0)==1;
    if ((c.dxgiPerfCores || c.dxgiGpuYield) &&
        (c.ndi || !c.isUdp() || !c.udpDxjp || c.captureMode!=0 || dxjpCopy))
        throw FatalError("独立调度实验仅支持 DXGI 专用 UDP，请关闭独立复制和其他采集方式。");
    if (c.dxgiPerfCores && c.fastWake)
        throw FatalError("采集线程性能核心选择与快速唤醒冲突，请关闭其中一项。");
    if (c.dxgiGpuYield && (c.gpuBoost || GetEnvironmentVariableW(L"ETHER_GPU_PRIORITY",nullptr,0)))
        throw FatalError("GPU 让步与提高优先级冲突，请关闭其中一项。");
    c.captureCopyQueue = c.captureMode==4 || dxjpCopy || (c.ndi && getInt({L"ndi_copy_queue"}, 0) == 1);
    c.ndiCaptureWake = c.ndi && getInt({L"ndi_capture_wake"}, 0) == 1;
    c.ndiPair = c.ndi && !c.ndiFilter && getInt({L"ndi_pair"}, 0) == 1;
    c.captureCadence = c.ndi ? getInt({L"ndi_cadence"},0)==1 :
        c.isUdp() && c.udpDxjp && (c.dxgiFineTimer || c.dxjpScreenWgc || getInt({L"dxjp_cadence"},0)==1);
    c.captureCopyOverlap = dxjpCopy || (c.captureCopyQueue && getInt({L"ndi_copy_overlap"},0)==1);
    c.ndiReadbackPrefetch = c.ndi && getInt({L"ndi_readback_prefetch"}, 0) == 1;
    c.ndiAdaptiveReadback = c.ndiReadbackPoll && getInt({L"ndi_adaptive_readback"}, 0) == 1;
    const int trialId = getInt({L"ndi_trial_id"}, 0);
    if (c.ndi && trialId > 0) c.ndiName += "-test-" + std::to_string(trialId);

    c.crop = getInt({L"crop", L"Crop"}, 640);
    c.fps = getInt({L"fps", L"Fps"}, 240);
    c.dxgiInlineSubmit = getInt({L"dxgi_inline_submit"},0)==1;
    if (c.dxgiInlineSubmit && !c.dxgiFineTimer)
        throw FatalError("精简驱动线程仅供专用 UDP 的 DXGI 高刷对照，请启用高刷或关闭此选项。");
    c.dxgiSpareCore = getInt({L"dxgi_spare_core"},0)==1;
    if (c.dxgiSpareCore && (!c.dxgiFineTimer || c.fps!=240 || c.fastWake || c.dxgiPerfCores))
        throw FatalError("避开首个物理核心仅用于专用 UDP 的 DXGI 高刷 240 FPS，请关闭快速唤醒和性能核选择。");
    c.quality = getInt({L"quality", L"Quality"}, 100);
    int mp = getInt({L"max_payload", L"MaxPayload"}, static_cast<int>(ether_stream::kDefaultMaxPayload));
    c.maxPayload = static_cast<uint32_t>(mp);

    // 合法范围集中定义：与 README/config.ini 注释保持一致（P1-8）。
    auto checkInt = [&](const wchar_t* key, int value, int lo, int hi, int def) -> int {
        if (value >= lo && value <= hi) return value;
        char cur[32], range[64];
        snprintf(cur, sizeof(cur), "%d", value);
        snprintf(range, sizeof(range), "%d..%d，留空用默认 %d", lo, hi, def);
        es::err::config(path, "Sender", es::err::wideToUtf8(key).c_str(), cur, range,
                        "用控制面板【1 配置向导】重填，或直接编辑 config.ini 的 [Sender] 节。");
        return def;
    };

    c.crop = checkInt(L"crop", c.crop, kCropMin, kCropMax, 640);
    if(c.ndi && !c.ndiFilter && !c.ndiPair && c.crop<=576 && c.crop%16==0 &&
       IsProcessorFeaturePresent(PF_AVX2_INSTRUCTIONS_AVAILABLE))
        c.ndiTexture = checkInt(L"ndi_texture", getInt({L"ndi_texture"},0), 0, 2, 0);
    c.fps = checkInt(L"fps", c.fps, 0, kFpsMax, 240);
    c.ndiWorkerWake = c.ndi && getInt({L"ndi_worker_wake"}, c.ndiAutoWake && c.fps>0 && c.fps<=200 ? 1 : 0)==1;
    c.reuseJpeg = dxjpCopy && c.captureMode==3 && c.crop>=192 && c.crop<=512;
    if (c.captureMode==0 && c.isUdp() && !c.ndi && c.udpDxjp && c.captureCadence) {
        c.dxgiPointerPredict = getInt({L"dxgi_pointer_predict"},0)==1;
        const bool fixed = getInt({L"dxgi_merge_guard"},0)==1;
        if (fixed && c.dxgiPointerPredict)
            throw FatalError("防合并与指针预测只能选择一种。请关闭其中一项再启动。");
        c.dxgiMergeGuard = fixed || c.dxgiPointerPredict;
    }
    c.quality = ::ether_stream::jpegQuality(c.quality);
    if (c.dxgiFineTimer && ::ether_stream::preferMappedYield(
            c.dxgiFineTimer, c.crop, c.fps, c.quality, c.jpegRestart, c.jpegDetail,
            c.dxgiFence || c.dxgiEarlyRelease || c.dxgiPerfCores || c.dxgiMergeGuard ||
            c.dxgiSpareCore || c.dxgiInlineSubmit ||
            c.dxjpBatch || c.gpuBoost || c.fastWake || GetEnvironmentVariableW(L"ETHER_GPU_PRIORITY",nullptr,0) ||
            !getStr({L"dxjp_mapped_readback",L"dxgi_gpu_yield"}).empty())) {
        c.mappedReadback = true;
        c.dxgiGpuYield = true;
    }
    const int rawLimit = getInt({L"udp_raw_max_bytes"}, 0);
    if (rawLimit != 0) {
        c.udpRawLimit = static_cast<size_t>(checkInt(L"udp_raw_max_bytes", rawLimit, 1024,
                                                    static_cast<int>(kUdpRawMax), 0));
    }
    c.maxPayload = static_cast<uint32_t>(
        checkInt(L"max_payload", static_cast<int>(c.maxPayload),
                 kMaxPayloadMin, kMaxPayloadMax, 1400));
    return c;
}

std::string lower(std::string s) {
    for (char& ch : s) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return s;
}

std::string normalizeGuid(const std::string& s) {
    std::string r;
    for (char ch : s) {
        if (ch == '{' || ch == '}' || ch == ' ' || ch == '\t') continue;
        r.push_back(ch);
    }
    return lower(r);
}

bool parseMac(const std::string& text, std::array<uint8_t, 6>& out) {
    std::string hex;
    for (unsigned char ch : text) {
        if ((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F')) {
            hex.push_back(static_cast<char>(ch));
        }
    }
    if (hex.size() != 12) return false;
    for (int i = 0; i < 6; ++i) {
        out[i] = static_cast<uint8_t>(strtoul(hex.substr(i * 2, 2).c_str(), nullptr, 16));
    }
    return true;
}

std::string macToString(const std::array<uint8_t, 6>& m) {
    char buf[32] = {};
    snprintf(buf, sizeof(buf), "%02X:%02X:%02X:%02X:%02X:%02X",
             m[0], m[1], m[2], m[3], m[4], m[5]);
    return buf;
}

// 从 pcap 名 \Device\NPF_{GUID} 中提取花括号内的 GUID，与 AdapterName 匹配。
std::array<uint8_t, 6> resolveLocalMac(const std::string& pcapName) {
    std::string target;
    size_t l = pcapName.find('{');
    size_t r = pcapName.find('}', l == std::string::npos ? 0 : l);
    if (l != std::string::npos && r != std::string::npos) {
        target = normalizeGuid(pcapName.substr(l, r - l + 1));
    }
    if (target.empty()) {
        throw FatalError("无法从所选 Npcap 网卡名提取 GUID：" + pcapName
                         + "。下一步：控制面板【1 配置向导】重新选择网卡。");
    }
    ULONG size = 0;
    DWORD rc = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_ALL_INTERFACES,
                                    nullptr, nullptr, &size);
    if (rc != ERROR_BUFFER_OVERFLOW) {
        es::err::win32("GetAdaptersAddresses(查询长度)", rc,
                       "运行控制面板【6 一键诊断】检查管理员权限与 Npcap。");
        throw FatalError("获取网卡列表长度失败");
    }
    std::vector<uint8_t> buffer(size);
    auto* head = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
    rc = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_ALL_INTERFACES,
                              nullptr, head, &size);
    if (rc != NO_ERROR) {
        es::err::win32("GetAdaptersAddresses(读取网卡列表)", rc,
                       "以管理员身份重新运行控制面板；仍失败运行【6 一键诊断】。");
        throw FatalError("获取网卡列表失败");
    }
    for (auto* a = head; a; a = a->Next) {
        if (!a->AdapterName) continue;
        if (normalizeGuid(std::string(a->AdapterName)) != target) continue;
        if (a->PhysicalAddressLength != 6) {
            throw FatalError("所选 AdapterGuid 对应网卡的 MAC 地址长度异常，拒绝伪造地址");
        }
        std::array<uint8_t, 6> mac{};
        memcpy(mac.data(), a->PhysicalAddress, 6);
        return mac;
    }
    throw FatalError("未找到 AdapterGuid 对应的网卡，无法获取源 MAC 地址。"
                     "下一步：控制面板【2 配置向导】重新选择网卡，或运行【6 一键诊断】。");
}

// 按 adapter_guid（Npcap 名或纯 GUID）解析网卡的 IPv4，用于 UDP 绑定。
// 留空 GUID 时返回空串，表示由 OS 路由自动选出口。
static std::string resolveAdapterIPv4(const std::string& adapterGuid,
                                     const std::string& configPath,
                                     IN_ADDR destination, unsigned& ifIndex) {
    std::string target = normalizeGuid(adapterGuid);
    // Npcap 名是 \Device\NPF_{GUID}，GetAdaptersAddresses 的 AdapterName 只有 {GUID}；
    // 比较前统一成纯 GUID，避免 UDP 模式误报“找不到网卡”。
    const size_t npf = target.rfind("npf_");
    if (npf != std::string::npos) target = target.substr(npf + 4);
    if (target.empty()) return {};
    ULONG size = 0;
    DWORD rc = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_ALL_INTERFACES,
                                     nullptr, nullptr, &size);
    if (rc != ERROR_BUFFER_OVERFLOW) {
        es::err::win32("GetAdaptersAddresses(查询UDP绑定网卡)", rc,
                       "运行控制面板【6 一键诊断】；或清空 adapter_guid 走 OS 默认路由。");
        return {};
    }
    std::vector<uint8_t> buf(size);
    auto* head = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
    rc = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_ALL_INTERFACES,
                               nullptr, head, &size);
    if (rc != NO_ERROR) {
        es::err::win32("GetAdaptersAddresses(读取UDP绑定网卡)", rc,
                       "清空 adapter_guid 走 OS 默认路由后重试。");
        return {};
    }
    for (auto* a = head; a; a = a->Next) {
        if (!a->AdapterName) continue;
        if (normalizeGuid(std::string(a->AdapterName)) != target) continue;
        if (a->OperStatus != IfOperStatusUp || a->IfIndex == 0) {
            es::err::log("[错误] 所选发射网卡未连接，或没有启用 IPv4：%s。"
                         "下一步：检查网线或 WiFi 连接，再到设置页重选网卡。", adapterGuid.c_str());
            return {};
        }
        SOCKADDR_INET peer{};
        peer.Ipv4.sin_family = AF_INET;
        peer.Ipv4.sin_addr = destination;
        SOCKADDR_INET source{};
        MIB_IPFORWARD_ROW2 route{};
        const DWORD routeError = ::GetBestRoute2(nullptr, a->IfIndex, nullptr, &peer, 0,
                                                 &route, &source);
        if (routeError != NO_ERROR) {
            es::err::win32("从所选网卡查找通往接收端的 IPv4 路由", routeError,
                           "确认填的是接收电脑的 IPv4，且所选发射网卡能到达该 IP；"
                           "也可在设置页使用自动选卡。");
            return {};
        }
        char ip[INET_ADDRSTRLEN]{};
        if (source.si_family != AF_INET || source.Ipv4.sin_addr.s_addr == 0 ||
            !::inet_ntop(AF_INET, &source.Ipv4.sin_addr, ip, sizeof(ip))) {
            es::err::log("[错误] 所选网卡没有可用于该目标的 IPv4 地址：%s。"
                         "下一步：检查这张网卡的 IPv4 设置，或改用自动选卡。", adapterGuid.c_str());
            return {};
        }
        ifIndex = a->IfIndex;
        return ip;
    }
    es::err::config(configPath, "Sender", "adapter_guid", adapterGuid.c_str(),
                    "须存在于本机网卡列表（运行控制面板【2 查看网卡】确认）",
                    "回控制面板【1 配置向导】重选网卡；或清空 adapter_guid 走 OS 默认路由。");
    return {};
}

// 按实际链路速率选最快且 OperStatus=Up 的网卡（不依赖描述字符串）。
// 用 pcap 名中的 GUID 关联 IP_ADAPTER_ADDRESSES.AdapterName。
// 返回空串表示速率查询失败或全部网卡非 Up，调用方回退描述匹配并给警告。
static std::string fastestByLinkSpeed(Npcap::pcap_if* devs) {
    ULONG size = 0;
    DWORD rc = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_ALL_INTERFACES,
                                    nullptr, nullptr, &size);
    if (rc != ERROR_BUFFER_OVERFLOW) return {};
    std::vector<uint8_t> buf(size);
    auto* head = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
    rc = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_ALL_INTERFACES,
                              nullptr, head, &size);
    if (rc != NO_ERROR) return {};
    // 只认真实以太网口：IfType=6 且 MAC 6 字节。排除 Meta Tunnel/WAN Miniport 等虚拟网卡的虚假高速率。
    // (小写 GUID -> TransmitLinkSpeed[bit/s], OperStatus)
    std::vector<std::pair<std::string, std::pair<ULONG64, DWORD>>> speeds;
    for (auto* a = head; a; a = a->Next) {
        if (!a->AdapterName) continue;
        if (a->IfType != 6 /* IF_TYPE_ETHERNET_CSMACD */) continue;
        if (a->PhysicalAddressLength != 6) continue;
        if (a->TransmitLinkSpeed == 0) continue;
        speeds.push_back({normalizeGuid(a->AdapterName),
                          {a->TransmitLinkSpeed, a->OperStatus}});
    }
    std::string best;
    ULONG64 bestSpeed = 0;
    for (auto* d = devs; d; d = d->next) {
        if (!d->name || (d->flags & 0x1) != 0) continue; // 跳过 loopback
        std::string nm(d->name);
        size_t l = nm.find('{');
        size_t r = nm.find('}', l == std::string::npos ? 0 : l);
        if (l == std::string::npos || r == std::string::npos) continue;
        std::string g = normalizeGuid(nm.substr(l, r - l + 1));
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

std::wstring exeDirW(); // 前向声明：使配置错误可给出绝对路径

// 供 resolveTargetMac 生成实际配置文件绝对路径（而非固定 bin/config.ini）。
std::wstring cfgPathForError() {
    if (!g_configPathW.empty()) return g_configPathW;
    return exeDirW() + L"config.ini";
}

std::array<uint8_t, 6> resolveTargetMac(const Config& c) {
    if (!c.targetMac.empty()) {
        std::array<uint8_t, 6> mac{};
        if (!parseMac(c.targetMac, mac)) {
            char cur[128];
            snprintf(cur, sizeof(cur), "%.100s", c.targetMac.c_str());
            es::err::config(cfgPathForError(), "Sender", "target_mac", cur,
                            "6 组十六进制，格式 XX:XX:XX:XX:XX:XX",
                            "运行【1 配置向导】重新扫描对端 MAC，或手工填写对端网卡物理地址。");
            throw FatalError("[Sender] target_mac 格式无效");
        }
        return mac;
    }
    if (c.targetIp.empty()) {
        es::err::config(cfgPathForError(), "Sender", "target_ip/target_mac", "(均为空)",
                        "至少填写 target_mac 或 target_ip 之一",
                        "运行【1 配置向导】填写对端 MAC/IP。");
        throw FatalError("[Sender] target_ip 与 target_mac 不能同时为空");
    }
    unsigned long ip = inet_addr(c.targetIp.c_str());
    if (ip == INADDR_NONE) {
        char cur[64];
        snprintf(cur, sizeof(cur), "%.60s", c.targetIp.c_str());
        es::err::config(cfgPathForError(), "Sender", "target_ip", cur,
                        "合法 IPv4 地址，如 192.168.1.20",
                        "运行【1 配置向导】重新填写对端 IP。");
        throw FatalError("[Sender] target_ip 不是合法 IPv4 地址");
    }
    ULONG mac[2] = {0, 0};
    ULONG len = 6;
    DWORD rc = SendARP(ip, 0, reinterpret_cast<PULONG>(mac), &len);
    if (rc != NO_ERROR || len < 6) {
        es::err::win32("SendARP(解析目标 MAC)", rc,
                       "检查 target_ip 是否直连可达、网线/防火墙；或手工填写 [Sender] target_mac。");
        throw FatalError("SendARP 解析目标 MAC 失败");
    }
    std::array<uint8_t, 6> out{};
    memcpy(out.data(), mac, 6);
    return out;
}

class JpegCompressor {
public:
    JpegCompressor() : handle_(tjInitCompress()) {
        if (!handle_) {
            es::err::log("[错误] 对象=JPEG压缩器 原因=turbojpeg tjInitCompress 返回空句柄"
                         "（DLL 缺失或不兼容）。下一步：确认 third_party/libjpeg-turbo/bin 中存在 turbojpeg.dll。");
            throw FatalError("JPEG 压缩器初始化失败 (tjInitCompress)");
        }
        outBuf_ = tjAlloc(initialCapacity());
        if (!outBuf_) {
            tjDestroy(handle_);
            handle_ = nullptr;
            es::err::log("[错误] 对象=JPEG输出缓冲 原因=tjAlloc 分配 %lu 字节失败（内存不足）"
                         "。下一步：关闭其他程序释放内存后重试。", initialCapacity());
            throw FatalError("JPEG 输出缓冲分配失败 (tjAlloc)");
        }
        outCap_ = initialCapacity();
    }
    ~JpegCompressor() {
        if (outBuf_) tjFree(outBuf_);
        if (handle_) tjDestroy(handle_);
    }
    JpegCompressor(const JpegCompressor&) = delete;
    JpegCompressor& operator=(const JpegCompressor&) = delete;

    void configureBands(bool assist,ether_stream::JpegBandTiming* timing) noexcept {
        bands_.configure(assist,timing);
    }
    bool setRestartRows(int rows) {
        parallel_ = rows>0 && std::thread::hardware_concurrency()>=8 &&
                    !GetEnvironmentVariableW(L"LANSTREAM_SERIAL_JPEG", nullptr, 0);
        return tj3Set(handle_,TJPARAM_RESTARTROWS,rows)==0;
    }
    int compress(const unsigned char* src, int w, int pitch, int h,
                 int quality, int sampling, unsigned long& outSize) {
        // The capacity belongs to this allocation. Never infer it from the last
        // compressed length or free a pointer that TurboJPEG may have replaced.
        if (w != width_ || h != height_ || sampling != sampling_) {
            const auto needed = tjBufSize(w, h, sampling);
            if (!needed || needed > INT_MAX) return -1;
            if (needed > outCap_) {
                auto* replacement = tjAlloc(static_cast<int>(needed));
                if (!replacement) return -1;
                tjFree(outBuf_);
                outBuf_ = replacement;
                outCap_ = needed;
            }
            width_ = w; height_ = h; sampling_ = sampling;
        }
        if (parallel_ && bands_.run(handle_,outBuf_,outCap_,src,w,pitch,h,quality,sampling,outSize))
            return 0;
        unsigned long size = outCap_;
        unsigned char* buf = outBuf_;
        int rc = tjCompress2(handle_, src, w, pitch, h, TJPF_BGRA,
                             &buf, &size, sampling, quality, TJFLAG_FASTDCT | TJFLAG_NOREALLOC);
        if (rc != 0) return rc;
        outSize = size;
        return 0;
    }
    const unsigned char* outBuf() const noexcept { return outBuf_; }
    const char* lastError() const noexcept { return tjGetErrorStr2(handle_); }

private:
    static constexpr unsigned long initialCapacity() noexcept {
        return 1024UL * 1024UL;
    }
    tjhandle handle_ = nullptr;
    unsigned char* outBuf_ = nullptr;
    unsigned long outCap_ = 0;
    int width_ = 0, height_ = 0, sampling_ = -1;
    bool parallel_ = false;
    ether_stream::JpegBands bands_;
};

struct App {
    // Outlive both workers and queued D3D resources, including mapped readback.
    ether_stream::FlipHint hint;
    CaptureBoost boost;
    screenshot::Writer screenshots;
    Config cfg;
    std::array<uint8_t, 6> srcMac{};
    std::array<uint8_t, 6> dstMac{};
    Npcap::pcap_t* pcapHandle = nullptr;
    Npcap* np = nullptr;
    ether_stream::UdpSender udp;   // UDP 模式独占；ETHER 模式不使用
    NdiSender ndi;
    NdiWorkerProbe workerProbe;
    std::string bindIp;            // UDP 模式按 adapter_guid 解析出的本地 IPv4（留空走路由）

    std::atomic<bool> quit{false};
    std::atomic<bool> encodeRunning{false};
    std::atomic<bool> captureReady{false};
    std::atomic<bool> captureDone{false};
    std::atomic<bool> encodeFailed{false};
    std::atomic<DWORD> captureTid{0};

    std::mutex consoleMtx;
    std::mutex errorMtx;
    std::string captureError;

    // Declare before queue: destruction follows both joins and queued lease release.
    ether_stream::MappedReadback readbackPool;
    struct Task {
        ether_stream::MappedReadback::Lease mapping;
        std::shared_ptr<ether_stream::NdiSlot> slot;
        DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
        bool pendingCopy = false;
        const uint8_t* pixels() const { return slot ? slot->pixels : (mapping ? mapping->bytes : bgra.data()); }
        std::vector<uint8_t> bgra;
        int w = 0;
        int h = 0;
        int pitch = 0;
        uint32_t seq = 0;
        uint64_t presentQpc = 0;
        uint32_t accumulated = 0;
        uint64_t captureUs = 0;  // 采集到达 QPC，用于端到端延迟测试
        uint64_t copyUs = 0, mappedUs = 0;
        uint64_t copiedUs=0, flushedUs=0, mapStartUs=0, unmappedUs=0, readCycles=0;
        uint64_t enqueueUs = 0;  // 入队时刻，用于 queue 阶段耗时
    };
    std::mutex queueMtx;
    std::condition_variable queueCv;
    std::queue<Task> queue;  // 容量 1：只保留最新帧
    // 采集/编码双线程复用 BGRA 缓冲，避免每帧 1.6MB 堆分配。
    std::mutex recycleMtx;
    ether_stream::ReadbackCache readbackCache;
    std::atomic<uint32_t> frameSeq{0};

    std::atomic<uint64_t> sentFrames{0};
    std::atomic<uint64_t> wireBytes{0};
    // Single writer. Publish only changes, never lock or format in the capture loop.
    std::atomic<uint64_t> predictionWaits{0}, predictionBypasses{0};
    std::atomic<uint64_t> dxgiPointerOnly{0}, dxgiMerged{0}, replaced{0}, mergeWaits{0};
    uint64_t cancelledOnStop = 0; // capture thread only, read after join
    std::atomic<uint64_t> dropped{0};   // 队列覆盖/编码/发送失败
    std::atomic<uint64_t> skipped{0};   // 目标帧率主动节流，不算丢失

    struct StageStat {
        std::atomic<uint64_t> us{0};
        std::atomic<uint64_t> cnt{0};
    };
    StageStat readbackStat;
    StageStat queueStat;
    StageStat encodeStat;
    StageStat sendStat;
    StageStat captureStat;       // 相邻到达帧间隔（采集间隔）
    StageStat captureJitterStat; // 抖动 = |实测间隔 - 目标间隔|
    std::atomic<uint64_t> lastArrivalUs{0};

    // 黑帧诊断（仅编码线程访问）
    uint64_t lastBlackSampleUs = 0;
    uint64_t blackStartUs = 0;
    bool lastFrameWasBlack = false;
    bool blackLogged = false;

    // 热路径限频状态（P0-1）
    es::err::RateState jpegFailRate;
    es::err::RateState jpegBigRate;
    es::err::RateState sendFailRate;
    es::err::RateState mapFailRate;
    es::err::RateState cropBorderRate;
    std::atomic<uint64_t> cropBorderSig{0};  // 黑边提示签名：源尺寸/黑边变化时只提示一次

    std::thread encodeThread;
    std::thread captureThread;
};

inline void addStat(App::StageStat& s, uint64_t us) {
    s.us.fetch_add(us);
    s.cnt.fetch_add(1);
}

// 编码线程用完的 BGRA 缓冲回到采集线程；只在容量变大时替换，避免抖动。
inline void recycleBgra(App& app, std::vector<uint8_t>&& buf) {
    if (buf.capacity() < 64u * 1024u) return;
    std::lock_guard<std::mutex> lk(app.recycleMtx);
    app.readbackCache.give(buf,app.cfg.ndi,app.cfg.isUdp() && app.cfg.udpDxjp);
}

App* g_app = nullptr;

void logLine(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char buf[1024] = {};
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (g_app) {
        std::lock_guard<std::mutex> lk(g_app->consoleMtx);
        fputs(buf, stdout);
        fputc('\n', stdout);
        fflush(stdout);
    } else {
        fputs(buf, stdout);
        fputc('\n', stdout);
        fflush(stdout);
    }
}

BOOL WINAPI ctrlHandler(DWORD type) {
    switch (type) {
    case CTRL_C_EVENT:
    case CTRL_BREAK_EVENT:
    case CTRL_CLOSE_EVENT:
    case CTRL_LOGOFF_EVENT:
    case CTRL_SHUTDOWN_EVENT:
        if (g_app) g_app->quit = true;
        return TRUE;
    default:
        return FALSE;
    }
}

// The encoder already owns a completed readback. Do not hold the WGC pool
// frame and wait for the same fence again on the capture thread twice a second.
void sampleBlackFrame(App& app, const App::Task& task, uint64_t sampleUs) {
    // 黑帧/前台诊断：仅每 ≥500ms 采样一次 16x16 网格，不做全帧扫描。
    if (sampleUs - app.lastBlackSampleUs >= 500000ULL) {
        app.lastBlackSampleUs = sampleUs;
        bool black = isBlackSample(
            task.pixels(), task.w, task.h, task.pitch);
        if (black) {
            if (app.blackStartUs == 0) app.blackStartUs = sampleUs;
            app.lastFrameWasBlack = true;
            if (!app.blackLogged
                && sampleUs - app.blackStartUs >= 1000000ULL) {
                FgWindowInfo fg = getForegroundInfo();
                std::wstring titleW = fg.title.empty() ? L"（无标题）" : fg.title;
                int need = ::WideCharToMultiByte(CP_UTF8, 0, titleW.c_str(), -1,
                                                  nullptr, 0, nullptr, nullptr);
                std::string title;
                if (need > 1) {
                    title.resize(static_cast<size_t>(need));
                    ::WideCharToMultiByte(CP_UTF8, 0, titleW.c_str(), -1,
                                           &title[0], need, nullptr, nullptr);
                    title.pop_back();
                }
                logLine("[警告] 连续黑帧≥1秒：seq=%u 裁剪=%dx%d 源格式=%d"
                        " 前台=%s PID=%lu 前台矩形=(%ld,%ld)-(%ld,%ld) 全屏=%d"
                        "（全屏独占游戏请用 Win+Ctrl+Shift+C/Alt+Enter 检查，"
                        "或降级为无边框窗口）",
                        task.seq, task.w, task.h,
                        static_cast<int>(task.format),
                        title.c_str(), static_cast<unsigned long>(fg.pid),
                        static_cast<long>(fg.rect.left), static_cast<long>(fg.rect.top),
                        static_cast<long>(fg.rect.right), static_cast<long>(fg.rect.bottom),
                        fg.fullscreen ? 1 : 0);
                app.blackLogged = true;
            }
        } else {
            if (app.lastFrameWasBlack && app.blackLogged) {
                logLine("[信息] 画面恢复（黑帧结束）");
            }
            app.blackStartUs = 0;
            app.lastFrameWasBlack = false;
            app.blackLogged = false;
        }
    }
}

// Let the consumer take the latest slot before another acquisition can replace it.
// Both threads still block normally. No extra polling or changes to game priorities.
static void handoffPriority(bool consumer) {
    HANDLE self=GetCurrentThread();
    const int old=GetThreadPriority(self);
    const int target=consumer ? THREAD_PRIORITY_HIGHEST : THREAD_PRIORITY_ABOVE_NORMAL;
    if (old!=THREAD_PRIORITY_ERROR_RETURN && old<target)
        SetThreadPriority(self,target);
    es::err::log("[DXGI] handoff consumer=%d old=%d current=%d",int(consumer),old,GetThreadPriority(self));
}

void encodeLoop(App& app, JpegCompressor& jpeg) {
    // 分片容量与帧上限同时生效：接收端最多 8MB / 4096 片。
    const size_t fragMax = std::min<size_t>(
        kMaxFrameBytes, static_cast<size_t>(kMaxFragCount) * app.cfg.maxPayload);
    // 裸 JPEG 单包不占分片容量；不能因为 max_payload 小而提前降质/丢帧。
    const bool dxjp = app.cfg.isUdp() && app.cfg.udpDxjp;
    const int sampling = dxjp && app.cfg.jpegDetail ? TJSAMP_440 : TJSAMP_420;
    const bool rawUdp = app.cfg.isUdp() && !dxjp && app.cfg.udpRaw;
    const bool chunkedRaw = rawUdp && app.cfg.udpRawChunked;
    const bool boundedRaw = rawUdp && !chunkedRaw && app.cfg.udpRawLimit != 0;
    const size_t maxJpeg = (dxjp || chunkedRaw) ? kMaxFrameBytes : boundedRaw ? app.cfg.udpRawLimit
        : rawUdp ? std::max(fragMax, kUdpRawMax) : fragMax;
    const int minQuality = ::ether_stream::kMinimumJpegQuality;
    std::vector<uint8_t> packet(34u + app.cfg.maxPayload);
    std::vector<uint8_t> udpPacket(sizeof(ether_stream::FrameHeader) + app.cfg.maxPayload);
    constexpr size_t kDxjpHeader = 48;
    const bool scatter = !GetEnvironmentVariableW(L"ETHER_COPY_PACKETS",nullptr,0);
    const size_t kDxjpPayload = app.cfg.dxjpPayload;
    // An independent entropy interval starts on the middle MCU row. Both
    // supported chroma modes have 16-pixel MCU height. No DXJP header change.
    int lastRestartRows=0;
    ether_stream::JpegRepeat<ether_stream::NdiSlot> previousJpeg;
    constexpr size_t kObsPacket = 1024;
    std::array<unsigned char, kDxjpHeader + 1400> phonePacket{};
    ether_stream::DxjpVectors vectors;
    bool vectorSend = false;
    std::unique_ptr<ether_stream::DxjpBatch> batch;
    static_assert(ether_stream::DxjpBatch::header == kDxjpHeader);
    if (dxjp && app.cfg.dxjpBatch) {
        if (app.udp.setSegmentationSize(static_cast<DWORD>(kDxjpHeader+kDxjpPayload))) {
            batch.reset(new ether_stream::DxjpBatch);
            es::err::log("[DXJP] batch=8 segment=%zu", kDxjpHeader+kDxjpPayload);
        } else {
            es::err::log("[DXJP] batch unavailable, using individual packets");
        }
    }
    // Keep the standard DXJP header and each datagram intact. If the
    // route is unavailable at startup, retain the address-per-send path.
    if (dxjp && scatter && app.cfg.dxgiFineTimer && !app.cfg.dxjpBatch &&
        app.cfg.crop == 320 && app.cfg.jpegRestart && !app.cfg.jpegDetail &&
        app.cfg.quality == 88 && kDxjpPayload == 1400 &&
        (app.cfg.fps == 165 || app.cfg.fps == 200 || app.cfg.fps == 240)) {
        const bool fixed = app.udp.fixPeer(app.cfg.targetIp, app.cfg.port);
        es::err::log("[DXJP] fastPeer=%d", int(fixed));
        // Keep the 48-byte headers separate. Windows splits every 1448 bytes,
        // including the headers. Only the final datagram may be short.
        vectorSend = fixed && app.udp.setSegmentationSize(static_cast<DWORD>(kDxjpHeader+kDxjpPayload));
        es::err::log("[DXJP] vector=%zu", vectorSend ? vectors.capacity : size_t{0});
    }
    uint32_t dxjpSequence = 1;
    // Diagnostic only. Hash the captured BGR samples, never the alpha or row padding.
    const bool sampleInput = g_dxjpTiming && (app.cfg.fingerprint || GetEnvironmentVariableW(L"ETHER_FRAME_CHECK", nullptr, 0));
    std::unique_ptr<char[]> gpuBuffer, bandBuffer;
    std::unique_ptr<FILE, decltype(&std::fclose)> gpuTrace(nullptr, &std::fclose);
    if (g_dxjpTiming && app.cfg.captureTrace && app.cfg.captureCopyQueue &&
        GetEnvironmentVariableW(L"LANSTREAM_COPY_TIMING", nullptr, 0)) {
        gpuTrace.reset(_wfsopen((g_configPathW + L".gpu.csv").c_str(), L"w", _SH_DENYNO));
        if (gpuTrace) {
            gpuBuffer.reset(new char[1024*1024]);
            std::setvbuf(gpuTrace.get(), gpuBuffer.get(), _IOFBF, 1024*1024);
            std::fprintf(gpuTrace.get(), "seq,acquired,startTick,endTick,tickHz\n");
        }
    }
    std::unique_ptr<FILE, decltype(&std::fclose)> bandTrace(nullptr, &std::fclose);
    ether_stream::JpegBandTiming bands{};
    const bool assistBands=dxjp && app.cfg.jpegRestart &&
        !(app.cfg.captureTrace && GetEnvironmentVariableW(L"LANSTREAM_BAND_BASELINE",nullptr,0));
    if(dxjp && app.cfg.captureTrace && g_dxjpTiming && GetEnvironmentVariableW(L"LANSTREAM_BAND_TIMING",nullptr,0)) {
        bandTrace.reset(_wfsopen((g_configPathW + L".bands.csv").c_str(),L"w",_SH_DENYNO));
        if(!bandTrace) throw FatalError("JPEG timing file unavailable");
        bandBuffer.reset(new char[2*1024*1024]);
        std::setvbuf(bandTrace.get(),bandBuffer.get(),_IOFBF,2*1024*1024);
        std::fprintf(bandTrace.get(),"seq,mainTid,lowerTid,ready,sampled,begin,dispatch,upperBegin,upperEnd,lowerBegin,lowerEnd,joined,end,submit,assist,attempts,maxWriteUs,writePart,maxPrepareUs,preparePart,sendCycles,reused\n");
    }
    jpeg.configureBands(assistBands,bandTrace ? &bands : nullptr);
    uint32_t inputHash=0;
    std::vector<uint8_t> previousInput;
    std::vector<uint8_t> ndiFiltered;
    if (app.cfg.ndiTexture) {
        ndiFiltered.resize(static_cast<size_t>(app.cfg.crop) * app.cfg.crop * 2);
        es::err::log("[NDI] UYVY BT601 texture=%d",app.cfg.ndiTexture);
    }
    const bool widePair = app.cfg.ndiPair && IsProcessorFeaturePresent(PF_AVX2_INSTRUCTIONS_AVAILABLE);
    if (app.cfg.ndiPair) es::err::log("[NDI] pair filter=4 avx2=%d", int(widePair));
    if (app.cfg.ndiFilter) es::err::log("[NDI] bounded horizontal filter=4");
    int previousWidth=0,previousHeight=0;
    unsigned long long revision=0;
    const uint16_t etherType = htons(static_cast<u_short>(ether_stream::kEtherType));
    const bool isUdp = app.cfg.isUdp();

    while (app.encodeRunning.load()) {
        App::Task task;
        {
            std::unique_lock<std::mutex> lk(app.queueMtx);
            app.queueCv.wait(lk, [&app]() {
                return !app.encodeRunning.load() || !app.queue.empty();
            });
            if (!app.encodeRunning.load()) break;
            if (app.queue.empty()) continue;
            task = std::move(app.queue.front());
            app.queue.pop();
        }
        // 无论正常发送还是 continue 退出，都把 BGRA 缓冲还给采集线程。
        struct BgraRecycler {
            App& app;
            App::Task& task;
            ~BgraRecycler() { recycleBgra(app, std::move(task.bgra)); }
        } bgraRecycler{app, task};
        uint64_t nowUs = steadyUs();
        if (task.enqueueUs && nowUs > task.enqueueUs) {
            addStat(app.queueStat, nowUs - task.enqueueUs);
        }

        if (task.pendingCopy) {
            if (FAILED(task.slot->wait())) throw FatalError("GPU 复制未完成，请关闭独立复制队列后重试。");
            nowUs = steadyUs();
            addStat(app.readbackStat, nowUs - task.captureUs);
        }
        auto t0 = std::chrono::steady_clock::now();
        sampleBlackFrame(app,task,nowUs);
        app.screenshots.sample(task.pixels(), task.w, task.h, task.pitch);
        const auto sampledUs=bandTrace ? steadyUs() : 0;
        if(app.cfg.verifyInput && (app.cfg.ndi || dxjp)) {
            // Compare displayed BGR pixels only. Row padding and alpha are not input.
            const size_t bytes=static_cast<size_t>(task.w)*4;
            bool changed=previousWidth!=task.w || previousHeight!=task.h;
            for(int y=0;!changed && y<task.h;++y){
                const auto* cur=task.pixels()+static_cast<size_t>(y)*task.pitch;
                const auto* prev=previousInput.data()+static_cast<size_t>(y)*bytes;
                if(!std::memcmp(cur,prev,bytes))continue;
                for(size_t x=0;x<bytes;x+=4){
                    if(cur[x]!=prev[x] || cur[x+1]!=prev[x+1] || cur[x+2]!=prev[x+2]){
                        changed=true;break;
                    }
                }
            }
            if(changed){
                previousWidth=task.w;previousHeight=task.h;
                previousInput.resize(bytes*task.h);
                for(int y=0;y<task.h;++y)
                    std::memcpy(previousInput.data()+static_cast<size_t>(y)*bytes,
                                task.pixels()+static_cast<size_t>(y)*task.pitch,bytes);
                std::fprintf(g_dxjpTiming,"input,%u,%llu\n",dxjpSequence,++revision);
            }
        }
        // Fingerprinting reads the retained BGRA surface. Keep it after send so
        // timing diagnostics never delay delivery of the measured frame.
        const auto traceInput = [&](uint32_t sequence) {
            if (gpuTrace && task.slot) {
                UINT64 ticks[2]{};
                if (task.slot->readTiming(ticks))
                    std::fprintf(gpuTrace.get(), "%u,%llu,%llu,%llu,%llu\n", sequence,
                                 task.captureUs, ticks[0], ticks[1], task.slot->tickHz);
            }
            if (!sampleInput || app.cfg.verifyInput) return;
            uint32_t hash=2166136261u;
            for(int row=0;row<task.h;row+=2){
                const auto* src=task.pixels()+static_cast<size_t>(row)*task.pitch;
                for(int x=0;x<task.w;x+=2){
                    uint32_t bgra=0;
                    std::memcpy(&bgra,src+4*x,4);
                    hash=(hash^(bgra&0xffffffu))*16777619u;
                }
            }
            if(sequence==1 || hash!=inputHash){
                std::fprintf(g_dxjpTiming,"input,%u,%u\n",sequence,hash);
                inputHash=hash;
            }
        };
        if (app.cfg.ndi) {
            const auto* pixels = task.pixels();
            int pitch = task.pitch;
            const bool packed = app.cfg.ndiTexture && task.w==app.cfg.crop && task.h==app.cfg.crop;
            if (packed) {
                const auto convert = app.cfg.ndiTexture==2 ? ether_stream::packNdiUyvy<true>
                                                           : ether_stream::packNdiUyvy<false>;
                convert(pixels, pitch, ndiFiltered.data(), task.w, task.h);
                pitch = task.w * 2;
                pixels = ndiFiltered.data();
            } else if (app.cfg.ndiFilter || app.cfg.ndiPair) {
                pitch = task.w * 4;
                const size_t bytes = static_cast<size_t>(pitch);
                const size_t size = bytes * task.h;
                if (ndiFiltered.size() != size) ndiFiltered.resize(size);
                if (widePair && pitch == task.pitch && bytes % 16 == 0) {
                    // Flatten only complete SIMD groups. Partial rows retain
                    // their original unpaired tail and must never cross pitch.
                    ether_stream::pairNdiAvx2(pixels, ndiFiltered.data(), size);
                } else {
                    const auto filter = app.cfg.ndiPair ? ether_stream::pairNdiRow : ether_stream::filterNdiRow;
                    for (int y = 0; y < task.h; ++y)
                        filter(pixels + static_cast<size_t>(y) * task.pitch, ndiFiltered.data() + y * bytes, bytes);
                }
                pixels = ndiFiltered.data();
            }
            const bool probeWorker = app.workerProbe.begin();
            const uint64_t sendStart = steadyUs();
            app.ndi.send(pixels, task.w, task.h, pitch,
                         app.cfg.fps > 0 ? app.cfg.fps : 60,
                         g_dxjpTiming ? (0x4c534e4400000000LL | dxjpSequence) : (std::numeric_limits<int64_t>::max)(), packed);
            const auto sentUs = steadyUs();
            if (probeWorker) {
                DWORD selected=0;
                if(app.workerProbe.finish(selected))
                    es::err::log("[NDI] workerWake=%d tid=%lu",int(selected!=0),selected);
            }
            addStat(app.sendStat, sentUs - sendStart);
            if (g_dxjpTiming) {
                traceInput(dxjpSequence);
                std::fprintf(g_dxjpTiming, "%u,%llu,%llu,%llu,1,%llu,%u,%llu,%llu,%llu,%llu", dxjpSequence,
                    static_cast<unsigned long long>(task.captureUs),
                    static_cast<unsigned long long>(sendStart), static_cast<unsigned long long>(sentUs),
                    static_cast<unsigned long long>(task.presentQpc), task.accumulated,
                    static_cast<unsigned long long>(task.enqueueUs), static_cast<unsigned long long>(task.copyUs),
                    static_cast<unsigned long long>(task.mappedUs), static_cast<unsigned long long>(nowUs));
                if(app.cfg.captureTrace)
                    std::fprintf(g_dxjpTiming,",%llu,%llu,%llu,%llu,%llu",task.copiedUs,task.flushedUs,
                                 task.mapStartUs,task.unmappedUs,task.readCycles);
                std::fputc('\n',g_dxjpTiming);
                if (!app.cfg.captureTrace && (dxjpSequence & 15u)==0) std::fflush(g_dxjpTiming);
                ++dxjpSequence;
            }
            app.sentFrames.fetch_add(1, std::memory_order_relaxed);
            continue;
        }
        unsigned long jpegSize = 0;
        if (dxjp && app.cfg.jpegRestart) {
            const int rows=task.h>=192 ? (task.h+31)/32 : 0;
            if (rows!=lastRestartRows) {
                if (!jpeg.setRestartRows(rows)) throw FatalError("JPEG restart interval unavailable");
                lastRestartRows=rows;
            }
        }
        int quality = app.cfg.quality;
        unsigned attempts=1;
        if(bandTrace) bands={};
        const auto beginEncodeUs=bandTrace ? steadyUs() : 0;
        // Each source sample still gets its own packet sequence and phone inference.
        // Reuse is allowed only after both fences and full lossless pixel comparison.
        if (app.cfg.reuseJpeg)
            jpegSize = previousJpeg.consume(task.slot, static_cast<unsigned>(task.w));
        const bool reused = jpegSize != 0;
        int rc = reused ? 0 : jpeg.compress(task.pixels(), task.w, task.pitch, task.h,
                               quality, sampling, jpegSize);
        if (rc == 0 && jpegSize > maxJpeg) {
            int step = jpegSize > maxJpeg * 2 ? 10 : 5;
            while (rc == 0 && jpegSize > maxJpeg && quality > minQuality) {
                quality -= step;
                if (quality < minQuality) quality = minQuality;
                ++attempts;
                rc = jpeg.compress(task.pixels(), task.w, task.pitch, task.h,
                                   quality, sampling, jpegSize);
            }
        }
        const auto endEncodeUs=bandTrace ? steadyUs() : 0;
        uint64_t encUs = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - t0).count());
        addStat(app.encodeStat, encUs);

        if (rc != 0) {
            app.dropped.fetch_add(1);
            // 热路径：复用 jpegFailRate 限频，避免编码失败时同步刷屏阻塞编码线程。
            es::err::logRate(app.jpegFailRate,
                "[错误] 帧序号=%u 对象=%s 原因=%s。下一步：检查 crop 与画质设置；运行控制面板【6 一键诊断】。",
                task.seq, "JPEG压缩",
                jpeg.lastError() ? jpeg.lastError() : "tjCompress2 返回非零");
            continue;
        }
        if (jpegSize == 0 || jpegSize > maxJpeg) {
            app.dropped.fetch_add(1);
            if (boundedRaw) {
                es::err::logRate(app.jpegBigRate,
                    "[警告] 裸 JPEG 大小 %lu 字节，接收设备的配置上限为 %zu 字节，已跳过该帧。"
                    "下一步：减小裁剪尺寸，或在确认接收软件支持更大数据包后提高 udp_raw_max_bytes。",
                    jpegSize, maxJpeg);
                continue;
            }
            es::err::logRate(app.jpegBigRate,
                "[警告] 帧序号=%u JPEG=%lu 字节超过单帧上限（%zu 字节 / %d 片，画质已降到 q=%d）。"
                "下一步：调小 [Sender] crop 或运行【1 配置向导】降低分辨率。",
                task.seq, jpegSize, maxJpeg, kMaxFragCount, quality);
            continue;
        }

        if (app.cfg.reuseJpeg && task.slot && quality == app.cfg.quality)
            previousJpeg.remember(task.slot, static_cast<unsigned>(task.w), jpegSize);

        // UDP 裸 JPEG：一帧一 datagram，无 LSTR 头；兼容 OBS/OBS 的 --raw。
        // 仅在 JPEG ≤ 60000B 时使用；超过则回退 LSTR 分片，避免超过 IPv4 65507。
        if (dxjp || (rawUdp && (chunkedRaw || jpegSize <= kUdpRawMax))) {
            uint64_t sendT0 = steadyUs();
            const size_t chunkSize = dxjp ? kDxjpPayload : chunkedRaw ? kObsPacket : jpegSize;
            const auto put32 = [&](size_t at, uint32_t value) {
                value = ::htonl(value);
                std::memcpy(phonePacket.data() + at, &value, sizeof(value));
            };
            const auto wireSequence = dxjpSequence;
            uint64_t firstReturnUs = 0;
            if (dxjp) {
                std::memcpy(phonePacket.data(), "DXJP", 4);
                phonePacket[5] = 1;
                phonePacket[7] = kDxjpHeader;
                put32(8, dxjpSequence);
                if (++dxjpSequence == 0) dxjpSequence = 1;
                put32(16, static_cast<uint32_t>((jpegSize + chunkSize - 1) / chunkSize));
                put32(20, jpegSize);
            }
            size_t offset = 0;
            size_t sentBytes = 0;
            uint32_t partIndex = 0;
            // Only the explicit JPEG trace timestamps individual datagrams.
            // The send call may also include descheduling. Cycles cover
            // the whole burst and must not be treated as wall time.
            uint64_t previousUs=sendT0, maxWriteUs=0, maxPrepareUs=0;
            uint32_t writePart=0, preparePart=0;
            ULONG64 firstCycle=0, sendCycles=0;
            const bool timedBurst=bandTrace && QueryThreadCycleTime(GetCurrentThread(),&firstCycle);
            while (offset < jpegSize) {
                if ((batch || vectorSend) && jpegSize-offset>chunkSize) {
                    const auto block = vectorSend
                        ? vectors.pack(phonePacket.data(),jpeg.outBuf(),jpegSize,offset,chunkSize,vectors.capacity)
                        : batch->pack(phonePacket.data(),jpeg.outBuf(),jpegSize,offset,chunkSize);
                    const auto writingUs=bandTrace ? steadyUs() : 0;
                    bool unsupported=false;
                    const bool ok = block.wire && (vectorSend
                        ? app.udp.sendVectors(vectors.parts.data(),static_cast<DWORD>(2*block.parts),block.wire,unsupported)
                        : app.udp.sendTo(app.cfg.targetIp,app.cfg.port,batch->data.data(),
                            block.wire,app.sendFailRate,nullptr,0,&unsupported));
                    if (!ok) {
                        vectorSend = false;
                        // Continue only on an explicit rejection of the entire
                        // write. Never replay a partial or ambiguous delivery.
                        batch.reset();
                        app.udp.setSegmentationSize(0);
                        es::err::log("[DXJP] batch retired, using individual packets");
                        if (unsupported) continue;
                        break;
                    }
                    partIndex+=block.parts;
                    if (bandTrace || (!offset && app.cfg.captureTrace)) {
                        const auto returnedUs=steadyUs();
                        if (!offset) firstReturnUs=returnedUs;
                        if (bandTrace) {
                            if (writingUs-previousUs>maxPrepareUs) {
                                maxPrepareUs=writingUs-previousUs;
                                preparePart=partIndex;
                            }
                            if (returnedUs-writingUs>maxWriteUs) {
                                maxWriteUs=returnedUs-writingUs;
                                writePart=partIndex;
                            }
                            previousUs=returnedUs;
                        }
                    }
                    sentBytes+=block.wire;
                    offset+=block.payload;
                    continue;
                }
                const size_t bytes = std::min(chunkSize, jpegSize - offset);
                const unsigned char* data = jpeg.outBuf() + offset;
                size_t packetSize = bytes;
                if (dxjp) {
                    put32(12, partIndex++);
                    put32(24, static_cast<uint32_t>(offset));
                    put32(28, static_cast<uint32_t>(bytes));
                    if (!scatter) {
                        std::memcpy(phonePacket.data() + kDxjpHeader, data, bytes);
                        data = phonePacket.data();
                    }
                    packetSize += kDxjpHeader;
                } else if (chunkedRaw && bytes < chunkSize) {
                    // 固定报文长度让下一帧从接收端的读取边界开始。
                    std::memcpy(phonePacket.data(), data, bytes);
                    std::memset(phonePacket.data() + bytes, 0, chunkSize - bytes);
                    data = phonePacket.data();
                    packetSize = chunkSize;
                }
                const auto writingUs=bandTrace ? steadyUs() : 0;
                if (!app.udp.sendTo(app.cfg.targetIp, app.cfg.port, data,
                                    packetSize, app.sendFailRate,
                                    dxjp && scatter ? phonePacket.data() : nullptr, kDxjpHeader)) break;
                if (bandTrace) {
                    const auto returnedUs=steadyUs();
                    if (!offset) firstReturnUs=returnedUs;
                    if (writingUs-previousUs>maxPrepareUs) {
                        maxPrepareUs=writingUs-previousUs;
                        preparePart=partIndex;
                    }
                    if (returnedUs-writingUs>maxWriteUs) {
                        maxWriteUs=returnedUs-writingUs;
                        writePart=partIndex;
                    }
                    previousUs=returnedUs;
                } else if (!offset && dxjp && app.cfg.captureTrace) firstReturnUs = steadyUs();
                offset += bytes;
                sentBytes += packetSize;
            }
            const bool ok = offset == jpegSize;
            app.wireBytes.fetch_add(static_cast<uint64_t>(sentBytes), std::memory_order_relaxed);
            if (!ok) app.dropped.fetch_add(1);
            const uint64_t sentUs = steadyUs();
            addStat(app.sendStat, sentUs - sendT0);
            if (dxjp && g_dxjpTiming) {
                if(bandTrace) {
                    ULONG64 endCycle=0;
                    if (timedBurst && QueryThreadCycleTime(GetCurrentThread(),&endCycle) && endCycle>=firstCycle)
                        sendCycles=endCycle-firstCycle;
                    std::fprintf(bandTrace.get(),"%u,%lu,%lu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%d,%u,%llu,%u,%llu,%u,%llu,%d\n",
                        wireSequence,GetCurrentThreadId(),bands.lowerTid,nowUs,sampledUs,beginEncodeUs,bands.dispatch,
                        bands.upperBegin,bands.upperEnd,bands.lowerBegin,bands.lowerEnd,bands.joined,endEncodeUs,
                        sendT0,int(assistBands),attempts,maxWriteUs,writePart,maxPrepareUs,preparePart,sendCycles,int(reused));
                }
                traceInput(wireSequence);
                std::fprintf(g_dxjpTiming, "%u,%llu,%llu,%llu,%d,%llu,%u,%llu,%llu,%llu,%llu", wireSequence,
                    static_cast<unsigned long long>(task.captureUs),
                    static_cast<unsigned long long>(sendT0), static_cast<unsigned long long>(sentUs), int(ok),
                    static_cast<unsigned long long>(task.presentQpc), task.accumulated,
                    static_cast<unsigned long long>(task.enqueueUs), static_cast<unsigned long long>(task.copyUs),
                    static_cast<unsigned long long>(task.mappedUs), static_cast<unsigned long long>(nowUs));
                if(app.cfg.captureTrace)
                    std::fprintf(g_dxjpTiming,",%llu,%llu,%llu,%llu,%llu",task.copiedUs,task.flushedUs,
                                 task.mapStartUs,task.unmappedUs,task.readCycles);
                if (app.cfg.captureTrace)
                    std::fprintf(g_dxjpTiming,",%llu,%zu,%zu",firstReturnUs,
                                 static_cast<size_t>(jpegSize),static_cast<size_t>(partIndex));
                std::fputc('\n',g_dxjpTiming);
                if (!app.cfg.captureTrace && (wireSequence & 15u) == 0) std::fflush(g_dxjpTiming);
            }
            app.sentFrames.fetch_add(ok ? 1 : 0);
            continue;
        }

        uint16_t fragCount = static_cast<uint16_t>(
            (jpegSize + app.cfg.maxPayload - 1) / app.cfg.maxPayload);
        if (fragCount == 0) fragCount = 1;

        uint64_t sendT0 = steadyUs();
        bool sendOk = true;
        for (uint16_t i = 0; i < fragCount; ++i) {
            size_t offset = static_cast<size_t>(i) * app.cfg.maxPayload;
            size_t payload = std::min<size_t>(app.cfg.maxPayload,
                                              static_cast<size_t>(jpegSize) - offset);
            if (isUdp) {
                // UDP datagram = FrameHeader(20B) + payload（无 14B 以太网头）。
                // 复用同一缓冲，避免每片堆分配（4K/大 crop 时片数可达数千）。
                ether_stream::FrameHeader fh{};
                fh.magic = ether_stream::kFrameMagic;
                fh.frame_seq = task.seq;
                fh.frag_index = i;
                fh.frag_count = fragCount;
                fh.frame_size = static_cast<uint32_t>(jpegSize);
                fh.payload_size = static_cast<uint32_t>(payload);
                memcpy(udpPacket.data(), &fh, sizeof(fh));
                memcpy(udpPacket.data() + sizeof(fh), jpeg.outBuf() + offset, payload);
                const int total = static_cast<int>(sizeof(fh) + payload);
                if (total > 65507) {
                    app.dropped.fetch_add(1);
                    es::err::logRate(app.sendFailRate,
                        "[错误] 帧序号=%u 分片序号=%u/%u UDP 数据报长度=%d 超过 IPv4 上限 65507，已丢弃。"
                        "下一步：减小 [Sender] max_payload（UDP 建议1200）。",
                        task.seq, i, fragCount, total);
                    sendOk = false;
                    break;
                }
                if (!app.udp.sendTo(app.cfg.targetIp, app.cfg.port,
                                     udpPacket.data(), static_cast<size_t>(total),
                                     app.sendFailRate)) {
                    app.dropped.fetch_add(1);
                    sendOk = false;
                    break;
                }
                app.wireBytes.fetch_add(total);
                continue;
            }

            memcpy(packet.data(), app.dstMac.data(), 6);
            memcpy(packet.data() + 6, app.srcMac.data(), 6);
            memcpy(packet.data() + 12, &etherType, 2);

            ether_stream::FrameHeader fh{};
            fh.magic = ether_stream::kFrameMagic;
            fh.frame_seq = task.seq;
            fh.frag_index = i;
            fh.frag_count = fragCount;
            fh.frame_size = static_cast<uint32_t>(jpegSize);
            fh.payload_size = static_cast<uint32_t>(payload);
            memcpy(packet.data() + 14, &fh, sizeof(fh));
            memcpy(packet.data() + 34, jpeg.outBuf() + offset, payload);

            int total = static_cast<int>(34 + payload);
            int sendRc = app.np->sendpacket(app.pcapHandle, packet.data(), total);
            if (sendRc != 0) {
                app.dropped.fetch_add(1);
                const char* raw = app.np->geterr
                    ? app.np->geterr(app.pcapHandle) : nullptr;
                es::err::logRate(app.sendFailRate,
                    "[错误] 帧序号=%u 分片序号=%u/%u pcap_sendpacket 失败：返回码=%d "
                    "pcap错误=%s 目标MAC=%s。下一步：控制面板【6 一键诊断】，以管理员身份重启发送端；检查网卡/网线。",
                    task.seq, i, fragCount, sendRc,
                    es::err::pcapWin32Detail(raw).c_str(),
                    macToString(app.dstMac).c_str());
                sendOk = false;
                break;
            }
            app.wireBytes.fetch_add(total);
        }
        addStat(app.sendStat, steadyUs() - sendT0);
        app.sentFrames.fetch_add(sendOk ? 1 : 0);
    }
}

void captureMain(App& app) {
    app.captureTid = GetCurrentThreadId();

    try {
        if (app.hint.capture>=0)
            es::err::log("[DXGI] flipHint capture=%d",int(ether_stream::FlipHint::apply(app.hint.capture)));
        if (app.cfg.jpegHandoff) handoffPriority(false);
        // Only the blocking DXGI consumer gets a higher normal-class priority.
        // Keep the JPEG producer, timers, CPU masks and process priority intact.
        if (app.cfg.dxgiFineTimer && !app.cfg.fastWake && !app.cfg.ndi &&
            !app.cfg.dxgiPerfCores && !app.cfg.dxgiSpareCore &&
            !GetEnvironmentVariableW(L"LANSTREAM_AUTO_REFRESH_CORE",nullptr,0) &&
            GetEnvironmentVariableW(L"LANSTREAM_CAPTURE_GUARD",nullptr,0)) {
            HANDLE self=GetCurrentThread();
            const int old=GetThreadPriority(self);
            if (old!=THREAD_PRIORITY_ERROR_RETURN && old<THREAD_PRIORITY_HIGHEST)
                SetThreadPriority(self, THREAD_PRIORITY_HIGHEST);
            es::err::log("[DXGI] captureGuard old=%d current=%d",old,GetThreadPriority(self));
        }
        // The selection dies with this thread. No process-wide policy changes.
        if (app.cfg.dxgiPerfCores) {
            ULONG selected=0;
            const DWORD error=ether_stream::CaptureCpu::apply(selected);
            es::err::log("[DXGI] perfCores=%d tid=%lu error=%lu selected=%lu",
                         int(!error && selected), GetCurrentThreadId(), error, selected);
        }
        // ---------- 1. 枚举适配器/输出，定位主显示器 ----------
        ComPtr<IDXGIFactory1> factory;
        HRESULT hr = ::CreateDXGIFactory1(IID_PPV_ARGS(&factory));
        if (FAILED(hr) || !factory) {
            es::err::hresult("CreateDXGIFactory1", hr,
                             "DXGI 运行时缺失或显卡驱动不支持 Desktop Duplication",
                             "更新显卡驱动；运行控制面板【6 一键诊断】；确认远程桌面会话已连接。");
            throw FatalError("创建 DXGI 工厂失败");
        }

        HMONITOR primary = ::MonitorFromWindow(::GetDesktopWindow(), MONITOR_DEFAULTTOPRIMARY);
        ComPtr<IDXGIAdapter1> chosenAdapter;
        ComPtr<IDXGIOutput> chosenOutput;
        for (UINT ai = 0; ; ++ai) {
            ComPtr<IDXGIAdapter1> adapter;
            if (factory->EnumAdapters1(ai, &adapter) == DXGI_ERROR_NOT_FOUND) break;
            for (UINT oi = 0; ; ++oi) {
                ComPtr<IDXGIOutput> output;
                if (adapter->EnumOutputs(oi, &output) == DXGI_ERROR_NOT_FOUND) break;
                DXGI_OUTPUT_DESC od{};
                output->GetDesc(&od);
                if (od.AttachedToDesktop && od.Monitor == primary) {
                    chosenAdapter = adapter;
                    chosenOutput = output;
                    break;
                }
            }
            if (chosenOutput) break;
        }
        if (!chosenOutput) {
            // 主显示器未匹配时，回退到第一个已连接输出。
            for (UINT ai = 0; !chosenOutput; ++ai) {
                ComPtr<IDXGIAdapter1> adapter;
                if (factory->EnumAdapters1(ai, &adapter) == DXGI_ERROR_NOT_FOUND) break;
                for (UINT oi = 0; ; ++oi) {
                    ComPtr<IDXGIOutput> output;
                    if (adapter->EnumOutputs(oi, &output) == DXGI_ERROR_NOT_FOUND) break;
                    DXGI_OUTPUT_DESC od{};
                    output->GetDesc(&od);
                    if (od.AttachedToDesktop) {
                        chosenAdapter = adapter;
                        chosenOutput = output;
                        break;
                    }
                }
            }
        }
        if (!chosenOutput) {
            throw FatalError("未找到主显示器的 DXGI 输出，无法启动 Desktop Duplication");
        }

        DXGI_OUTPUT_DESC outDesc{};
        chosenOutput->GetDesc(&outDesc);
        UINT screenW = static_cast<UINT>(outDesc.DesktopCoordinates.right
                                         - outDesc.DesktopCoordinates.left);
        UINT screenH = static_cast<UINT>(outDesc.DesktopCoordinates.bottom
                                         - outDesc.DesktopCoordinates.top);
        if (screenW == 0 || screenH == 0) {
            throw FatalError("主显示器分辨率异常（0×0），无法启动采集");
        }
        logLine("[信息] DXGI 主显示器：%ls，%ux%u，输出=%ls",
                outDesc.DeviceName, screenW, screenH,
                outDesc.DeviceName);

        // ---------- 2. 在拥有主输出的适配器上创建 D3D11 设备 ----------
        ComPtr<ID3D11Device> device;
        ComPtr<ID3D11DeviceContext> ctx;
        D3D_FEATURE_LEVEL featureLevel{};
        // Ask only this capture device to avoid internal driver workers.
        // Do not set SINGLETHREADED: resource lifetimes can span threads.
        const UINT deviceFlags = D3D11_CREATE_DEVICE_BGRA_SUPPORT |
            (app.cfg.dxgiInlineSubmit ? UINT(D3D11_CREATE_DEVICE_PREVENT_INTERNAL_THREADING_OPTIMIZATIONS) : 0u);
        hr = ::D3D11CreateDevice(chosenAdapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                 deviceFlags, nullptr, 0,
                                 D3D11_SDK_VERSION, device.GetAddressOf(),
                                 &featureLevel, ctx.GetAddressOf());
        if (FAILED(hr) || !device) {
            // 指定适配器创建失败时，回退默认硬件设备。
            hr = ::D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                     deviceFlags, nullptr, 0,
                                     D3D11_SDK_VERSION, device.GetAddressOf(),
                                     &featureLevel, ctx.GetAddressOf());
        }
        if (FAILED(hr) || !device || !ctx) {
            es::err::hresult("D3D11CreateDevice", hr,
                             "显卡驱动不支持 D3D11 或设备已被移除",
                             "更新显卡驱动；确认未在远程桌面断开会话中启动；重插显示器后重试。");
            throw FatalError("D3D11 设备创建失败");
        }

        if (app.cfg.dxgiInlineSubmit) {
            const UINT actual = device->GetCreationFlags();
            if (!(actual & D3D11_CREATE_DEVICE_PREVENT_INTERNAL_THREADING_OPTIMIZATIONS))
                throw FatalError("当前驱动未接受精简线程选项，请关闭 dxgi_inline_submit 后重试。");
            es::err::log("[DXGI] inlineSubmit=1 flags=0x%x",actual);
        }
        // Per-device scheduling experiment. Never change system-wide GPU settings.
        if (app.cfg.dxgiGpuYield) {
            ComPtr<IDXGIDevice> gpu;
            INT priority=0;
            HRESULT result=device.As(&gpu);
            if (SUCCEEDED(result)) result=gpu->SetGPUThreadPriority(-1);
            if (SUCCEEDED(result)) result=gpu->GetGPUThreadPriority(&priority);
            es::err::log("[DXGI] gpuYield=%d priority=%d hr=0x%08X",
                         int(SUCCEEDED(result) && priority==-1), priority, static_cast<unsigned>(result));
        }
        if (app.cfg.gpuBoost) {
            int status=app.boost.start(device.Get());
            es::err::log("[GPU] Boost request status=%d (0=accepted)",status);
        }
        ether_stream::ReadbackEvent readbackEvent;
        if (app.cfg.gpuEvent) {
            const bool ready = readbackEvent.init(ctx.Get(),app.cfg.dxgiFence);
            es::err::log("[DXGI] fence=%d earlyRelease=%d",int(ready && app.cfg.dxgiFence),
                         int(app.cfg.dxgiEarlyRelease));
            es::err::log("[GPU] readback event %s",ready ? "enabled" : "unavailable; using Map");
        }
        const bool pollReadback = app.cfg.ndiReadbackPoll;
        const bool flushCopy = app.cfg.gpuFlush || pollReadback;
        ether_stream::NdiReadbackPolicy readback;
        const bool adaptiveReadback = app.cfg.ndiAdaptiveReadback;
        if (app.cfg.ndiReadbackPrefetch) es::err::log("[NDI] readback prefetch=4096");
        if (adaptiveReadback) es::err::log("[NDI] readback poll=adaptive, max=500us, flush=1");
        else if (pollReadback) es::err::log("[NDI] readback poll=500us, flush=1");
        const bool fastGpu = GetEnvironmentVariableW(L"ETHER_GPU_PRIORITY", nullptr, 0) != 0;
        if (fastGpu) {
            Microsoft::WRL::ComPtr<IDXGIDevice> gpuDevice;
            if (SUCCEEDED(device.As(&gpuDevice))) {
                const auto hrPriority = gpuDevice->SetGPUThreadPriority(3);
                es::err::log("[GPU] priority=3 hr=0x%08X", static_cast<unsigned>(hrPriority));
            }
        }
        // ---------- 3. 中心裁剪/黑边填充用的 staging 纹理（固定 crop×crop） ----------
        // 始终按 crop×crop 输出；源不足时居中放置，四周补黑边。
        UINT cropW = static_cast<UINT>(std::max(app.cfg.crop, 1));
        UINT cropH = cropW;
        UINT stagingW = cropW;
        UINT stagingH = cropH;
        D3D11_TEXTURE2D_DESC sd{};
        sd.Width = stagingW;
        sd.Height = stagingH;
        sd.MipLevels = 1;
        sd.ArraySize = 1;
        sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        sd.SampleDesc.Count = 1;
        sd.Usage = D3D11_USAGE_STAGING;
        sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> staging;
        hr = device->CreateTexture2D(&sd, nullptr, &staging);
        if (FAILED(hr) || !staging) {
            es::err::hresult("CreateTexture2D(staging)", hr,
                             "尺寸超出显卡上限或显存不足",
                             "调小 [Sender] crop（≤屏幕短边）后重试；关闭占用显存的程序。");
            throw FatalError("创建 staging 纹理失败");
        }

        // ---------- 4. 建立 Desktop Duplication（优先 DuplicateOutput1，回退 DuplicateOutput） ----------
        ComPtr<IDXGIOutputDuplication> duplication;

        std::unique_ptr<ether_stream::surface::Reader> sharedFrame;
        if (app.cfg.captureMode==4) sharedFrame=std::make_unique<ether_stream::surface::Reader>();
        bool useMapping = app.cfg.mappedReadback;
        if (useMapping) {
            const auto status = app.readbackPool.init(device.Get(), ctx.Get(), sd);
            useMapping = SUCCEEDED(status);
            if (!useMapping) es::err::log("[GPU] mapped staging unavailable hr=%08X; using CPU copy",unsigned(status));
        }
        // Unmap only after the encoder has been notified. The current
        // frame is protected by its lease, as is any slow previous consumer.
        const bool overlapUnmap = useMapping && readbackEvent.active() &&
            app.cfg.dxgiFineTimer && app.cfg.dxgiGpuYield &&
            app.cfg.crop == 320 && app.cfg.quality == 88 && app.cfg.jpegRestart &&
            !app.cfg.jpegDetail && app.cfg.fps == 240;
        if (overlapUnmap) es::err::log("[GPU] deferUnmap=2");
        bool mappingLogged = false;
        ether_stream::NdiCopyQueue copyQueue;
        bool independent = app.cfg.captureCopyQueue || sharedFrame;
        // No frames have been published yet. Touch both buffers now so a
        // concurrent JPEG send need not allocate while the GPU is mapped.
        if (!independent && !useMapping && app.cfg.isUdp() && app.cfg.udpDxjp) {
            const size_t bytes = size_t(stagingW)*4*stagingH;
            try { app.readbackCache.warm(bytes); }
            catch (const std::bad_alloc&) { /* best effort; use ordinary growth */ }
        }
        const HRESULT copyInit = independent ? copyQueue.init(chosenAdapter.Get(), ctx.Get(), stagingW, stagingH,
            app.cfg.captureTrace && g_dxjpTiming && GetEnvironmentVariableW(L"LANSTREAM_COPY_TIMING", nullptr, 0),
            sharedFrame.get(),app.cfg.capturePid,app.cfg.captureWindow,app.cfg.reuseJpeg) : S_OK;
        if (sharedFrame && FAILED(copyInit)) {
            es::err::log("[Capture] Shared surface unavailable hr=%08X",unsigned(copyInit));
            throw FatalError("共享画面不可用。请确认源程序支持共享、使用相同显卡和裁剪尺寸，或改用窗口采集。");
        }
        if (FAILED(copyInit)) {
            independent = false;
            es::err::log("[GPU] COPY unavailable, fallback D3D11 hr=%08X", unsigned(copyInit));
        }
        bool displayPaced = false;
        bool useBoundedCadence = false;
        ether_stream::DxjpCadence dxjpCadence;
        ether_stream::DxgiMergeGuard mergeGuard;
        struct WakeTimer {
            HANDLE handle = nullptr;
            ~WakeTimer() { if (handle) CloseHandle(handle); }
        } wake;
        LARGE_INTEGER frequency{};
        if (app.cfg.dxgiMergeGuard && QueryPerformanceFrequency(&frequency))
            wake.handle = CreateWaitableTimerExW(nullptr, nullptr,
                CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_MODIFY_STATE | SYNCHRONIZE);
        std::unique_ptr<ether_stream::NdiMonitorCapture> monitor;
        const HWND target=app.cfg.captureWindow;
        const auto targetValid = [&]() {
            DWORD owner=0;
            return GetWindowThreadProcessId(target,&owner) && owner==app.cfg.capturePid &&
                   IsWindowVisible(target) && !IsIconic(target) && GetAncestor(target,GA_ROOT)==target;
        };
        const bool tryMonitor = app.cfg.captureMode==1 || app.cfg.captureMode==3;
        if (app.cfg.dxjpScreenWgc)
            es::err::log("[Capture] DXJP screen WGC preset, cropped pool, GPU event, cadence");
        std::unique_ptr<char[]> wgcBuffer;
        std::unique_ptr<FILE,decltype(&std::fclose)> wgcLog(nullptr,&std::fclose);
        std::unique_ptr<FILE,decltype(&std::fclose)> waitLog(nullptr,&std::fclose);
        unsigned wgcIndex=0;
        if(tryMonitor && app.cfg.captureTrace && GetEnvironmentVariableW(L"LANSTREAM_WGC_TIMING",nullptr,0)) {
            wgcLog.reset(_wfsopen((g_configPathW+L".wgc.csv").c_str(),L"w",_SH_DENYNO));
            waitLog.reset(_wfsopen((g_configPathW+L".wait90.csv").c_str(),L"w",_SH_DENYNO));
            if(!waitLog) throw FatalError("WGC wait timing unavailable");
            std::fprintf(waitLog.get(),"begin,tid,limit_us,status,wake,serial,callback,empty,updates,firstRelative,relative,expired\n");
            if(!wgcLog) throw FatalError("WGC timing file unavailable");
            wgcBuffer.reset(new char[2*1024*1024]);
            std::setvbuf(wgcLog.get(),wgcBuffer.get(),_IOFBF,2*1024*1024);
            std::fprintf(wgcLog.get(),"acquired,tid,notifier,serial,stable,updates,callback,wake,got,drained,selected,request,resource,relative,calGpu,calCpu,calBegin,calEnd\n");
        }
        ether_stream::CaptureTimer fineTimer;
        auto buildDuplication = [&](bool recovering, const char* reasonText) -> bool {
            if (!fineTimer.release())
                throw FatalError("无法释放高刷计时请求。请停止发射，切回常规 DXGI。");
            const char* phase = recovering ? "重建" : "启动";
            int attempts = 0;
            int backoff = 0;
            HRESULT lastHr = DXGI_ERROR_NOT_CURRENTLY_AVAILABLE;
            for (int i = 0; !app.quit.load(); ++i) {
                copyQueue.resetSources();
                duplication.Reset();
                mergeGuard.configure(0, 0);
                backoff = (i == 0) ? 0 : std::min(1000, 25 << std::min(6, i - 1));
                for (int left = backoff; left > 0 && !app.quit.load(); left -= 50)
                    ::Sleep(static_cast<DWORD>(std::min(left, 50)));
                if (app.quit.load()) break;
                ++attempts;

                if (target && (recovering || !targetValid()))
                    throw FatalError("指定窗口已关闭、最小化或尺寸变化，发射已停止。请重新选择窗口。");
                if (app.cfg.captureMode==4) {
                    // A publisher may tick at a different refresh than the primary output.
                    // Give a fresh frame one slot of jitter only at native rate or above.
                    MONITORINFOEXW monitorInfo{};
                    monitorInfo.cbSize=sizeof(monitorInfo);
                    DEVMODEW mode{};
                    mode.dmSize=sizeof(mode);
                    displayPaced = app.cfg.captureCadence && app.cfg.fps>0 &&
                        GetMonitorInfoW(MonitorFromWindow(target,MONITOR_DEFAULTTONULL), &monitorInfo) &&
                        EnumDisplaySettingsW(monitorInfo.szDevice,ENUM_CURRENT_SETTINGS,&mode) &&
                        mode.dmDisplayFrequency>1 && mode.dmDisplayFrequency<=UINT(app.cfg.fps);
                    es::err::log("[Capture] shared surface v2 source=window crop=%u hz=%lu displayPaced=%d",
                                 stagingW,mode.dmDisplayFrequency,int(displayPaced));
                    es::err::log("[GPU] direct COPY overlap=%d",int(app.cfg.captureCopyOverlap));
                    return true;
                }
                if (monitor) {
                    if (app.cfg.wgcCropPool)
                        throw FatalError(app.cfg.dxjpScreenWgc ? "WGC 桌面采集中断。请在运行页切回 DXGI 后重试。" :
                                         "WGC 屏幕采集已中断。请检查分辨率或关闭 wgc_crop_pool 后重试。");
                    monitor.reset();
                    es::err::log("[Capture] WGC interrupted, switching to DXGI");
                }
                if (tryMonitor && !recovering && i == 0) {
                    try {
                        unsigned buffers=2;
                        wchar_t experiment[8]{};
                        if(target && wgcLog && GetEnvironmentVariableW(L"LANSTREAM_WGC_BUFFERS",experiment,8)==1 &&
                           experiment[0]>=L'1' && experiment[0]<=L'3')
                            buffers=unsigned(experiment[0]-L'0');
                        monitor = std::make_unique<ether_stream::NdiMonitorCapture>(device.Get(), outDesc.Monitor,target, bool(wgcLog), app.cfg.fps,buffers,
                            app.cfg.wgcCropPool ? stagingW : 0u, app.cfg.wgcCropPool ? stagingH : 0u);
                        if (wgcLog) es::err::log("[Capture] WGC buffers=%u content=%ux%u pool=%ux%u",buffers,
                            monitor->contentWidth(),monitor->contentHeight(),monitor->xAxis().extent,monitor->yAxis().extent);
                        if(target && !targetValid()) throw FatalError("指定窗口已变化，发射已停止。");
                        DEVMODEW display{};
                        display.dmSize = sizeof(display);
                        displayPaced = app.cfg.captureCadence && app.cfg.fps > 0 &&
                            EnumDisplaySettingsW(outDesc.DeviceName, ENUM_CURRENT_SETTINGS, &display) &&
                            display.dmDisplayFrequency > 1 && display.dmDisplayFrequency <= UINT(app.cfg.fps);
                        if (displayPaced) es::err::log("[Capture] display-paced hz=%lu",display.dmDisplayFrequency);
                        es::err::log("[Capture] WGC cursor=off timestamp=acquire source=%s",target?"window":"monitor");
                        return true;
                    } catch (const winrt::hresult_error& ex) {
                        if(target) throw FatalError("无法采集指定窗口。请检查窗口状态，或改用桌面采集。");
                        if(app.cfg.dxjpScreenWgc) throw FatalError("无法启动 WGC 桌面采集。请在运行页切回 DXGI 后重试。");
                        if(app.cfg.wgcCropPool) throw FatalError("无法启动缩小帧池的屏幕采集。请关闭 wgc_crop_pool 后重试。");
                        es::err::log("[Capture] WGC unavailable hr=%08X, switching to DXGI", unsigned(ex.code().value));
                    }
                }
                ComPtr<IDXGIOutput5> out5;
                if (SUCCEEDED(chosenOutput.As(&out5))) {
                    DXGI_FORMAT fmt = DXGI_FORMAT_B8G8R8A8_UNORM;
                    lastHr = out5->DuplicateOutput1(device.Get(), 0, 1, &fmt, &duplication);
                } else {
                    lastHr = DXGI_ERROR_UNSUPPORTED;
                }
                if (FAILED(lastHr) || !duplication) {
                    ComPtr<IDXGIOutput1> out1;
                    if (SUCCEEDED(chosenOutput.As(&out1))) {
                        lastHr = out1->DuplicateOutput(device.Get(), &duplication);
                    }
                }
                if (SUCCEEDED(lastHr) && duplication) {
                    DXGI_OUTDUPL_DESC dd{};
                    duplication->GetDesc(&dd);
                    // At native refresh an early DXGI wake is usually jitter, not
                    // a surplus frame. Bound credit to one period, never duplicate.
                    DEVMODEW mode{};
                    mode.dmSize = sizeof(mode);
                    const bool validMode = EnumDisplaySettingsW(outDesc.DeviceName, ENUM_CURRENT_SETTINGS, &mode)
                                           && mode.dmDisplayFrequency > 1;
                    if (app.cfg.dxgiFineTimer) {
                        const bool eligible=validMode && ether_stream::CaptureTimer::eligible(
                            mode.dmDisplayFrequency,app.cfg.fps);
                        const bool enabled=eligible && fineTimer.acquire();
                        es::err::log("[DXGI] fineTimer=%d eligible=%d requested100ns=%lu",
                            int(enabled),int(eligible),ether_stream::CaptureTimer::interval);
                        if (!enabled) logLine("[提示] 高刷计时未生效，继续使用常规计时。请确认屏幕和目标都达到 165 Hz，且系统支持 0.5 ms 计时。");
                    }
                    displayPaced = app.cfg.captureCadence && app.cfg.fps > 0 && validMode &&
                                   mode.dmDisplayFrequency <= UINT(app.cfg.fps);
                    // Apply only to an explicitly paced desktop DXJP stream.
                    // Above or at refresh, keep the existing full-period allowance.
                    dxjpCadence.reset();
                    useBoundedCadence = !app.cfg.ndi && app.cfg.captureMode == 0 &&
                        app.cfg.captureCadence && app.cfg.fps > 0 && validMode &&
                        mode.dmDisplayFrequency > UINT(app.cfg.fps);
                    if (useBoundedCadence)
                        es::err::log("[Capture] bounded cadence hz=%lu target=%d",mode.dmDisplayFrequency,app.cfg.fps);
                    if (displayPaced)
                        es::err::log("[Capture] display-paced hz=%lu", mode.dmDisplayFrequency);
                    if (app.cfg.dxgiMergeGuard) {
                        if (displayPaced && wake.handle)
                            mergeGuard.configure(mode.dmDisplayFrequency, unsigned(app.cfg.fps), app.cfg.dxgiPointerPredict);
                        es::err::log("[Capture] dxgiMergeGuard eligible=%d hz=%lu predict=%d",
                                     int(mergeGuard.enabled()), mode.dmDisplayFrequency, int(app.cfg.dxgiPointerPredict));
                    }
                    logLine("[信息] DXGI 采集%s：原因=%s 尝试=%d 退避=%dms 格式=%d %ux%u",
                            phase, reasonText, attempts, backoff,
                            static_cast<int>(dd.ModeDesc.Format),
                            dd.ModeDesc.Width, dd.ModeDesc.Height);
                    return true;
                }
                const bool temporarilyUnavailable = lastHr == E_ACCESSDENIED ||
                    lastHr == DXGI_ERROR_ACCESS_LOST || lastHr == kDxgiSessionDisconnected ||
                    lastHr == DXGI_ERROR_NOT_CURRENTLY_AVAILABLE;
                if (attempts >= 8 && (!recovering || !temporarilyUnavailable)) break;
                if (attempts == 8 || (attempts > 8 && attempts % 15 == 0)) {
                    logLine("[提示] 正在等待桌面恢复采集：%s，HRESULT=0x%08X（%s）。"
                            "请解锁或重新连接发射电脑的桌面，程序会自动重试。",
                            reasonText, static_cast<unsigned>(lastHr), es::err::hrSymbol(lastHr));
                }
            }
            if (!app.quit.load()) {
                es::err::hresult("DuplicateOutput", lastHr,
                    (std::string("连续 8 次建立失败，阶段=") + phase + " 原因=" + reasonText).c_str(),
                    "确认桌面会话已连接；以管理员运行；全屏独占游戏改无边框；运行【6 一键诊断】。");
                std::lock_guard<std::mutex> lk(app.errorMtx);
                app.captureError = std::string("DXGI Desktop Duplication 连续 8 次建立失败（原因：")
                                   + reasonText + "）";
            }
            return false;
        };

        if (!buildDuplication(false, "首次建立")) {
            app.captureDone = true;
            return;
        }

        if (sharedFrame) logLine("[信息] 已连接源程序的共享画面。");
        else if (monitor) logLine("[信息] Windows 图形捕获已启动，系统可能显示边框。");
        else logLine("[信息] DXGI 采集已启动：中心裁剪 %ux%u，目标 %d fps（无采集边框）",
                stagingW, stagingH, app.cfg.fps);
        app.captureReady = true;

        // Acquire 成功后必须 ReleaseFrame；用作用域守卫覆盖所有成功分支。
        struct FrameGuard {
            IDXGIOutputDuplication* dup;
            ether_stream::NdiMonitorCapture* monitor;
            ether_stream::surface::Reader* shared;
            FILE* trace;
            FILE* pointer;
            uint64_t begin, acquired;
            const DXGI_OUTDUPL_FRAME_INFO& info;
            uint64_t lockStart=0, locked=0, unlocked=0;
            uint64_t before=0, after=0;
            HRESULT result=S_OK;
            bool closed=false;
            HRESULT close() noexcept {
                if (!closed) {
                    closed=true;
                    before = trace ? steadyUs() : 0;
                    result = shared ? S_OK : monitor ? monitor->release() : dup->ReleaseFrame();
                    after = trace ? steadyUs() : 0;
                }
                return result;
            }
            ~FrameGuard() {
                close();
                if (trace) {
                    std::fprintf(trace,"%llu,%llu,%lld,%u,%llu,%llu,%llu,%llu,%llu,%ld\n",
                        begin, acquired, info.LastPresentTime.QuadPart, info.AccumulatedFrames,
                        lockStart, locked, unlocked, before, after, result);
                }
                // No cursor coordinates, shape payload or input events. Write
                // after releasing the frame; share the lifecycle clock.
                if (pointer) {
                    std::fprintf(pointer,"%llu,%lld,%u,%lld,%u,%d\n", acquired,
                        info.LastPresentTime.QuadPart, info.AccumulatedFrames,
                        info.LastMouseUpdateTime.QuadPart, info.PointerShapeBufferSize,
                        info.LastMouseUpdateTime.QuadPart ? int(info.PointerPosition.Visible != 0) : -1);
                }
            }
        };

        // Diagnostic captures also exit cooperatively. Keep the three diagnostic streams
        // buffered until close or a full buffer. Never flush them on an acquired
        // frame's critical path. Storage must outlive the FILE destructors.
        constexpr size_t traceUnit=1024*1024;
        std::unique_ptr<char[]> bulkTrace;
        if(app.cfg.captureTrace && (sharedFrame || monitor || app.cfg.captureCopyQueue || app.cfg.captureCadence))
            bulkTrace.reset(new char[4*traceUnit]);
        const auto bufferTrace=[&](FILE* stream,size_t offset,size_t units) {
            if(!bulkTrace) {
                std::setvbuf(stream,nullptr,_IOFBF,65536);
                return;
            }
            if(std::setvbuf(stream,bulkTrace.get()+offset*traceUnit,_IOFBF,units*traceUnit)!=0)
                throw FatalError("无法初始化采集诊断缓存。请关闭诊断后重试。");
        };
        // Separate file: the send trace cannot count frames rejected before enqueue.
        std::unique_ptr<FILE, decltype(&std::fclose)> cadence(nullptr, &std::fclose);
        std::unique_ptr<FILE, decltype(&std::fclose)> lifecycle(nullptr, &std::fclose);
        std::unique_ptr<FILE, decltype(&std::fclose)> pointerTrace(nullptr, &std::fclose);
        unsigned cadenceRows = 0;
        if (app.cfg.captureTrace && (app.cfg.ndi || app.cfg.captureMode || app.cfg.captureCopyQueue || app.cfg.captureCadence)) {
            pointerTrace.reset(_wfsopen((g_configPathW + L".pointer.csv").c_str(), L"w", _SH_DENYNO));
            if (pointerTrace) {
                bufferTrace(pointerTrace.get(),0,1);
                std::fprintf(pointerTrace.get(),"acquired,present,updates,mouse,shapeBytes,visible\n");
            } else es::err::log("[NDI] pointer trace unavailable");
            lifecycle.reset(_wfsopen((g_configPathW + L".lifecycle.csv").c_str(), L"w", _SH_DENYNO));
            if (lifecycle) {
                bufferTrace(lifecycle.get(),1,2);
                std::fprintf(lifecycle.get(),"begin,acquired,present,updates,lockStart,locked,unlocked,release,returned,hr\n");
            } else es::err::log("[NDI] lifecycle trace unavailable");
            cadence.reset(_wfsopen((g_configPathW + L".cadence.csv").c_str(), L"w", _SH_DENYNO));
            if (cadence) {
                bufferTrace(cadence.get(),3,1);
                std::fprintf(cadence.get(),"acquire_us,present_qpc,accumulated,skip\n");
            } else es::err::log("[NDI] cadence trace unavailable");
        }
        auto throttleBase = std::chrono::steady_clock::now();
        auto nextSend = throttleBase;
        double nextOffset = 0.0;
        bool throttleInit = false;
        uint64_t prevArrivalUs = 0;
        ether_stream::DxgiUpdates desktopUpdates;
        bool staticLogged = false;
        // 只有连续 1 秒无真实画面变化才判定静止；避免零星变化导致日志反复刷屏。
        uint64_t lastRealFrameUs = steadyUs();
        constexpr uint64_t kStaticThresholdUs = 1000000ULL;

        for (;;) {
            if (app.quit.load()) break;

            DXGI_OUTDUPL_FRAME_INFO fi{};
            ComPtr<IDXGIResource> resource;
            // No outstanding frame or queue lock here. An early return, timer
            // failure or a late wake never results in extra capture credit.
            if (mergeGuard.enabled()) {
                const auto delay = mergeGuard.takeWaitUs(steadyUs());
                if (delay) {
                    LARGE_INTEGER due{};
                    due.QuadPart = -static_cast<LONGLONG>(delay * 10);
                    // A millisecond wait timeout can race the high-resolution timer
                    // on a coarse Windows clock. Only the timer sets the pacing delay.
                    const BOOL scheduled = SetWaitableTimer(wake.handle, &due, 0, nullptr, nullptr, FALSE);
                    const DWORD result = scheduled ? WaitForSingleObject(wake.handle, 32) : WAIT_FAILED;
                    if (result != WAIT_OBJECT_0) {
                        const DWORD reason = result == WAIT_FAILED ? GetLastError() : result;
                        mergeGuard.configure(0, 0);
                        es::err::log("[Capture] dxgiMergeGuard timer disabled, armed=%d status=%lu",
                                     int(scheduled), reason);
                    } else {
                        app.mergeWaits.fetch_add(1, std::memory_order_relaxed);
                        if (mergeGuard.action() == ether_stream::DxgiMergeGuard::Action::Predicted)
                            app.predictionWaits.fetch_add(1, std::memory_order_relaxed);
                    }
                    if (app.quit.load()) break;
                }
            }
            const auto beginAcquire = lifecycle ? steadyUs() : 0;
            if (sharedFrame && FAILED(copyQueue.finishRead()))
                throw FatalError("共享画面 GPU 读回失败，请重新启动发射器。");
            HRESULT hr2 = sharedFrame ? sharedFrame->acquire(fi) : monitor ? monitor->acquire(fi) : duplication->AcquireNextFrame(16, &fi, &resource);
            if (monitor && monitor->last.expired) app.dropped.fetch_add(1);
            if (monitor && waitLog) {
                const auto& v=monitor->last;
                if(v.status==WAIT_TIMEOUT || v.empty || v.expired || fi.AccumulatedFrames>1) {
                    std::fprintf(waitLog.get(),"%llu,%lu,%lu,%lu,%lld,%llu,%lld,%d,%u,%lld,%lld,%d\n",
                        beginAcquire,GetCurrentThreadId(),v.timeoutUs,v.status,v.wake,v.count,v.cb,
                        int(v.empty),fi.AccumulatedFrames,v.firstRelative,(SUCCEEDED(hr2)||v.expired) ? v.relative : 0LL,int(v.expired));
                }
            }
            if (lifecycle && FAILED(hr2)) {
                const auto ended = steadyUs();
                std::fprintf(lifecycle.get(),"%llu,%llu,0,0,0,0,0,0,0,%ld\n",beginAcquire,ended,hr2);
            }
            if (target && !targetValid()) {
                if (monitor) monitor->release();
                throw FatalError("指定窗口已关闭或最小化，发射已停止。请重新选择窗口。");
            }
            if (hr2 == DXGI_ERROR_WAIT_TIMEOUT) {
                // 桌面静止：AcquireNextFrame 内部等待 16ms，不忙等、不重复发旧帧。
                // 连续 1 秒无真实画面变化才打印一次静止提示，避免零星变化刷屏。
                if (!staticLogged && steadyUs() - lastRealFrameUs >= kStaticThresholdUs) {
                    logLine("[信息] 桌面静止，等待画面变化");
                    staticLogged = true;
                }
                continue;
            }
            if (FAILED(hr2)) {
                if (sharedFrame) throw FatalError("共享画面已中断。请重新启动源程序和发射器。");
                const char* reason = "采集异常";
                if (hr2 == kDxgiSessionDisconnected) {
                    // RDP 会话断开；不退出进程，退避后重建采集。
                    es::err::hresult("AcquireNextFrame", hr2,
                        "远程桌面会话断开（SESSION_DISCONNECTED）",
                        "等待会话重新连接后自动重建；若不再使用请关闭控制面板窗口退出。");
                    for (int i = 0; i < 10 && !app.quit.load(); ++i) ::Sleep(50);
                    if (app.quit.load()) break;
                    reason = "远程会话断开，重建采集";
                } else if (hr2 == DXGI_ERROR_ACCESS_LOST) {
                    es::err::hresult("AcquireNextFrame", hr2,
                        "显示模式变化或会话切换，采集句柄失效（ACCESS_LOST）",
                        "自动重建采集；若频繁发生，退出全屏独占游戏或改无边框窗口。");
                    reason = "显示模式变化或会话切换，采集句柄失效";
                } else if (hr2 == DXGI_ERROR_NOT_CURRENTLY_AVAILABLE) {
                    es::err::hresult("AcquireNextFrame", hr2,
                        "采集暂不可用，可能被其他录屏/采集程序占用",
                        "关闭其他录屏/会议软件后自动重试；运行【6 一键诊断】。");
                    reason = "采集暂不可用，可能被其他录屏/采集程序占用";
                } else {
                    es::err::hresult("AcquireNextFrame", hr2,
                        "未归类的 DXGI 采集异常",
                        "更新显卡驱动并重连桌面会话；仍失败运行【6 一键诊断】。");
                    reason = "AcquireNextFrame 异常";
                }
                if (!buildDuplication(true, reason)) {
                    app.captureDone = true;
                    break;
                }
                continue;
            }

            const uint64_t acquireUs = steadyUs();
            struct LogAfterRelease {
                FILE* file;
                ether_stream::NdiMonitorCapture* capture;
                ether_stream::NdiCopyQueue& queue;
                unsigned& index;
                uint64_t acquired;
                UINT updates;
                ~LogAfterRelease() {
                    if(!file || !capture) return;
                    auto& v=capture->last;
                    UINT64 gpu=0,cpu=0;
                    LARGE_INTEGER begin{},end{};
                    if((index++ & 63u)==0) {
                        QueryPerformanceCounter(&begin);
                        if(!queue.clockPair(gpu,cpu)) gpu=cpu=0;
                        QueryPerformanceCounter(&end);
                    }
                    std::fprintf(file,"%llu,%lu,%lu,%llu,%d,%u,%lld,%lld,%lld,%lld,%lld,%lld,%lld,%lld,%llu,%llu,%lld,%lld\n",
                        acquired,GetCurrentThreadId(),v.notifier,v.count,int(v.stable),updates,v.cb,v.wake,v.got,
                        v.drained,v.selected,v.request,v.resource,v.relative,gpu,cpu,begin.QuadPart,end.QuadPart);
                }
            } observation{wgcLog.get(),monitor.get(),copyQueue,wgcIndex,acquireUs,fi.AccumulatedFrames};
            FrameGuard guard{ duplication.Get(), monitor.get(), sharedFrame.get(), lifecycle.get(), pointerTrace.get(), beginAcquire, acquireUs, fi };
            if (!bulkTrace && lifecycle && (cadenceRows & 31u) == 0 && fi.LastPresentTime.QuadPart)
                std::fflush(lifecycle.get());
            if (!bulkTrace && pointerTrace && (cadenceRows & 31u) == 0 && fi.LastPresentTime.QuadPart)
                std::fflush(pointerTrace.get());

            if (!monitor && !sharedFrame) {
                if (mergeGuard.enabled()) {
                    // Match steady_clock's QPC epoch without multiplying a
                    // long-running machine's absolute tick count by one million.
                    const auto stampUs = [hz = frequency.QuadPart](LARGE_INTEGER stamp) -> uint64_t {
                        const auto ticks = stamp.QuadPart;
                        return ticks > 0 ? uint64_t(ticks / hz) * 1000000 +
                            uint64_t(ticks % hz) * 1000000 / uint64_t(hz) : 0;
                    };
                    mergeGuard.observe(acquireUs, stampUs(fi.LastPresentTime),
                                       stampUs(fi.LastMouseUpdateTime), fi.AccumulatedFrames);
                    if (mergeGuard.action() == ether_stream::DxgiMergeGuard::Action::Bypass)
                        app.predictionBypasses.fetch_add(1, std::memory_order_relaxed);
                }
                const auto old = desktopUpdates;
                desktopUpdates.record(fi.LastPresentTime.QuadPart != 0, fi.LastMouseUpdateTime.QuadPart != 0,
                                      fi.AccumulatedFrames);
                if (desktopUpdates.pointerOnly != old.pointerOnly)
                    app.dxgiPointerOnly.store(desktopUpdates.pointerOnly, std::memory_order_relaxed);
                if (desktopUpdates.merged != old.merged)
                    app.dxgiMerged.store(desktopUpdates.merged, std::memory_order_relaxed);
            }

            // LastPresentTime==0：桌面没有新内容（常伴随光标更新），不产帧。
            // 这里也要给静止提示，否则用户只看到 FPS 很低，不知道是源端静止。
            if (fi.LastPresentTime.QuadPart == 0) {
                if (!staticLogged && acquireUs - lastRealFrameUs >= kStaticThresholdUs) {
                    logLine("[信息] 画面静止：DXGI 没有新帧，统计 FPS 低是正常现象；"
                            "移动窗口/播放视频/游戏后自动恢复。");
                    staticLogged = true;
                }
                continue;
            }

            lastRealFrameUs = acquireUs;
            if (staticLogged) {
                logLine("[信息] 画面恢复");
                staticLogged = false;
            }

            // 采集间隔/抖动：相邻真正到达的新帧（含被节流帧）。
            const uint64_t arrivalUs = acquireUs;
            if (prevArrivalUs && arrivalUs > prevArrivalUs) {
                uint64_t intervalUs = arrivalUs - prevArrivalUs;
                addStat(app.captureStat, intervalUs);
                if (app.cfg.fps > 0) {
                    uint64_t targetUs = 1000000ULL / static_cast<uint64_t>(app.cfg.fps);
                    uint64_t jitterUs = intervalUs > targetUs
                        ? intervalUs - targetUs : targetUs - intervalUs;
                    addStat(app.captureJitterStat, jitterUs);
                }
            }
            prevArrivalUs = arrivalUs;

            // 浮点累积节流：在拷贝前判断，被节流帧直接 ReleaseFrame。
            bool throttled = false;
            if (useBoundedCadence) {
                throttled = !dxjpCadence.take(arrivalUs, static_cast<unsigned>(app.cfg.fps));
                throttleInit = false;
            } else if (app.cfg.fps > 0) {
                const auto now = std::chrono::steady_clock::now();
                double interval = 1.0 / static_cast<double>(app.cfg.fps);
                if (!throttleInit) {
                    throttleBase = now;
                    nextOffset = 0.0;
                    nextSend = now;
                    throttleInit = true;
                }
                // Let a slightly early fresh frame use its own slot, without
                // advancing the schedule or accumulating extra send credit.
                const auto early = std::chrono::microseconds(app.cfg.captureCadence ? (displayPaced ? 1000000 : 250000) / app.cfg.fps : 0);
                if (now + early < nextSend) {
                    throttled = true;
                } else {
                    nextOffset += interval;
                    nextSend = throttleBase
                        + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                            std::chrono::duration<double>(nextOffset));
                    double lag = std::chrono::duration<double>(now - nextSend).count();
                    // Allow a short DXGI stall to recover on subsequent *fresh* frames.
                    // Never queue duplicates or build up credit across an idle desktop.
                    if (lag > std::min(0.040, interval * 6.0)) {
                        throttleBase = now;
                        nextOffset = interval;
                        nextSend = now
                            + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                std::chrono::duration<double>(interval));
                    }
                }
            }
            if (cadence) std::fprintf(cadence.get(),"%llu,%lld,%u,%d\n",
                static_cast<unsigned long long>(acquireUs), fi.LastPresentTime.QuadPart,
                fi.AccumulatedFrames, int(throttled));
            if (!bulkTrace && cadence && (++cadenceRows & 31u) == 0) std::fflush(cadence.get());
            if (throttled) {
                app.skipped.fetch_add(1);
                continue;
            }

            ComPtr<ID3D11Texture2D> src;
            D3D11_TEXTURE2D_DESC srcDesc{};
            if (sharedFrame) {
                // The external texture was checked once during queue setup.
                srcDesc.Width=stagingW;
                srcDesc.Height=stagingH;
                srcDesc.SampleDesc.Count=1;
                srcDesc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
            } else {
                if (monitor) {
                    if (FAILED(monitor->texture(src.GetAddressOf())) || !src)
                        throw FatalError("WGC 纹理读取失败，发射已停止。请重新选择采集源。");
                } else if (FAILED(resource.As(&src)) || !src) {
                    app.dropped.fetch_add(1);
                    continue;
                }
                src->GetDesc(&srcDesc);
            }
            // 可用区域居中；源小于 crop 时四周补黑边，输出仍为 crop×crop。
            const bool clipped = monitor && app.cfg.wgcCropPool;
            if (clipped && (srcDesc.Width != monitor->xAxis().extent || srcDesc.Height != monitor->yAxis().extent))
                throw FatalError(app.cfg.dxjpScreenWgc ? "WGC 画面尺寸已变化。请在运行页切回 DXGI 后重试。" :
                                 "WGC 帧池尺寸不匹配。请关闭 wgc_crop_pool 后重试。");
            UINT cw = std::min<UINT>(stagingW, srcDesc.Width);
            UINT ch = std::min<UINT>(stagingH, srcDesc.Height);
            if (cw == 0 || ch == 0) {
                app.dropped.fetch_add(1);
                continue;
            }
            const UINT sx = clipped ? monitor->xAxis().offset : (srcDesc.Width - cw) / 2;
            const UINT sy = clipped ? monitor->yAxis().offset : (srcDesc.Height - ch) / 2;
            UINT dx = (stagingW - cw) / 2;
            UINT dy = (stagingH - ch) / 2;
            const UINT rightPad = stagingW - cw - dx;
            const UINT bottomPad = stagingH - ch - dy;
            const bool padded = cw != stagingW || ch != stagingH;
            if (padded) {
                // 源尺寸/黑边像素不变时只提示一次；显示器或分辨率变化后重新提示。
                uint64_t borderSig = (static_cast<uint64_t>(srcDesc.Width) << 48)
                    | (static_cast<uint64_t>(srcDesc.Height) << 32)
                    | (static_cast<uint64_t>(dx) << 16) | dy;
                if (app.cropBorderSig.load() != borderSig) {
                    app.cropBorderSig.store(borderSig);
                    es::err::log(
                        "[提示] 源画面不足以覆盖裁剪区域：源画面=%ux%u 裁剪=%ux%u，"
                        "已居中并补黑边：左 %u、右 %u、上 %u、下 %u 像素。"
                        "下一步：调小 [Sender] crop 可消除黑边。",
                        srcDesc.Width, srcDesc.Height, stagingW, stagingH, dx, rightPad, dy, bottomPad);
                }
            }
            D3D11_BOX box{};
            box.left = sx; box.top = sy; box.front = 0;
            box.right = sx + cw; box.bottom = sy + ch; box.back = 1;
            const bool detailed = app.cfg.captureTrace;
            ULONG64 cycleStart=0;
            const bool cycles = detailed && QueryThreadCycleTime(GetCurrentThread(), &cycleStart);
            const auto copyUs = g_dxjpTiming ? steadyUs() : 0;
            App::Task task;
            if (independent && !padded) {
                bool fresh = false;
                HRESULT status = copyQueue.read(src.Get(), srcDesc, box, task.slot, fresh, app.cfg.captureCopyOverlap,sharedFrame.get());
                task.pendingCopy = SUCCEEDED(status) && app.cfg.captureCopyOverlap && !fresh;
                if (SUCCEEDED(status) && fresh) {
                    // Verify the first crop after each duplication setup against the same acquired frame.
                    ctx->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, src.Get(), 0, &box);
                    D3D11_MAPPED_SUBRESOURCE ref{};
                    status = ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &ref);
                    if (SUCCEEDED(status)) {
                        for (size_t y=0; y<stagingH; ++y) {
                            if (std::memcmp(static_cast<const uint8_t*>(ref.pData)+y*ref.RowPitch,
                                            task.slot->pixels+y*task.slot->pitch, size_t(stagingW)*4)!=0) {
                                status=E_FAIL;
                                break;
                            }
                        }
                        ctx->Unmap(staging.Get(), 0);
                    }
                    if (SUCCEEDED(status)) es::err::log("[GPU] COPY verified overlap=%d", int(app.cfg.captureCopyOverlap));
                }
                if (FAILED(status)) {
                    if (sharedFrame) throw FatalError("共享画面复制失败，请重新启动发射。");
                    task.slot.reset();
                    independent = false;
                    es::err::log("[GPU] COPY fallback D3D11 hr=%08X", unsigned(status));
                }
            }
            if (useMapping && !padded) {
                task.mapping = app.readbackPool.acquire(overlapUnmap && readbackEvent.active());
                if (!task.mapping) {
                    useMapping = false;
                    es::err::log("[GPU] mapped staging exhausted; using CPU copy");
                }
            }
            auto* destination = task.mapping ? task.mapping->image.Get() : staging.Get();
            if (!task.slot) ctx->CopySubresourceRegion(destination, 0, dx, dy, 0, src.Get(), 0, &box);

            const auto copiedUs = detailed ? steadyUs() : 0;
            const bool requestEvent = app.cfg.gpuEvent && !task.slot && readbackEvent.active();
            const bool eventPending = requestEvent && readbackEvent.submit();
            if (requestEvent && !eventPending)
                es::err::log("[GPU] readback signal retired; using Map");
            if (!task.slot && flushCopy && !eventPending) ctx->Flush();
            const auto flushedUs = detailed && flushCopy ? steadyUs() : copiedUs;
            // Only the private staging texture is accessed after ReleaseFrame.
            // No mapped fallback, WGC or shared resource may enter this path.
            if (app.cfg.dxgiEarlyRelease && !monitor && !sharedFrame && !task.mapping &&
                !task.slot && flushCopy) {
                src.Reset();
                resource.Reset();
                if (FAILED(guard.close())) {
                    app.dropped.fetch_add(1);
                    throw FatalError("无法归还桌面帧。请关闭提前归还并重新启动发射。");
                }
            }
            // Never wait on the recycling lock while the staging resource is mapped.
            if (!task.slot && !task.mapping) {
                std::lock_guard<std::mutex> lk(app.recycleMtx);
                app.readbackCache.take(task.bgra);
            }
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (eventPending && !readbackEvent.complete())
                es::err::log("[GPU] readback event retired; using Map");
            const auto mapStartUs = (detailed || adaptiveReadback) ? steadyUs() : 0;
            // Bound only the spin. Fall back to blocking Map on a busy GPU
            // so a missed deadline never discards a captured frame.
            HRESULT hrMap = DXGI_ERROR_WAS_STILL_DRAWING;
            if (task.slot) {
                mapped.RowPitch = task.slot->pitch;
                hrMap = S_OK;
            } else if (pollReadback && (!adaptiveReadback || readback.shouldPoll())) {
                const auto deadline = (adaptiveReadback ? mapStartUs : steadyUs()) + ether_stream::NdiReadbackPolicy::budgetUs;
                do {
                    hrMap = ctx->Map(destination, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
                    if (hrMap != DXGI_ERROR_WAS_STILL_DRAWING) break;
                    for (int spin=0; spin<32; ++spin) YieldProcessor();
                } while (steadyUs()<deadline);
            }
            const bool pollHit = SUCCEEDED(hrMap);
            if (hrMap == DXGI_ERROR_WAS_STILL_DRAWING)
                hrMap = ctx->Map(destination, 0, D3D11_MAP_READ, 0, &mapped);
            auto mappedUs = (g_dxjpTiming || adaptiveReadback) ? steadyUs() : 0;
            if (!task.slot && adaptiveReadback && SUCCEEDED(hrMap))
                readback.observe(pollHit, mappedUs - mapStartUs);
            if (FAILED(hrMap) && task.mapping) {
                // Retry the same acquired image; never enqueue an invalid pointer.
                task.mapping.reset();
                useMapping = false;
                es::err::log("[GPU] mapped staging map failed hr=%08X; using CPU copy",unsigned(hrMap));
                ctx->CopySubresourceRegion(staging.Get(), 0, dx, dy, 0, src.Get(), 0, &box);
                hrMap = ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped);
                if (g_dxjpTiming) mappedUs = steadyUs();
            }
            if (FAILED(hrMap)) {
                app.dropped.fetch_add(1);
                const HRESULT deviceError = device->GetDeviceRemovedReason();
                if (FAILED(deviceError)) {
                    es::err::hresult("显卡读回", deviceError, "显卡设备已重置或断开",
                                    "确认显示器和显卡已恢复后，在运行页重新点击“开始”。");
                    throw FatalError("显卡设备已重置或断开，无法继续读回桌面画面。");
                }
                es::err::logRate(app.mapFailRate,
                    "[警告] GPU 读回失败：HRESULT=0x%08X（%s）；"
                    "下一步=更新显卡驱动或降低裁剪尺寸；若每分钟多次出现，请记录日志反馈。",
                    static_cast<unsigned>(hrMap), es::err::hrSymbol(hrMap));
                continue;
            }
            task.captureUs = acquireUs;
            if (detailed) {
                task.copiedUs=copiedUs; task.flushedUs=flushedUs; task.mapStartUs=mapStartUs;
                ULONG64 endCycles=0;
                if(cycles && QueryThreadCycleTime(GetCurrentThread(), &endCycles) && endCycles>=cycleStart)
                    task.readCycles=endCycles-cycleStart;
            }
            task.copyUs = copyUs; task.mappedUs = mappedUs;
            task.presentQpc = fi.LastPresentTime.QuadPart;
            task.accumulated = fi.AccumulatedFrames;
            task.w = static_cast<int>(stagingW);
            task.h = static_cast<int>(stagingH);
            task.pitch = static_cast<int>(mapped.RowPitch);
            if (task.mapping) {
                task.mapping->bytes = static_cast<const uint8_t*>(mapped.pData);
                if (!mappingLogged) {
                    es::err::log("[GPU] mapped staging ready pitch=%u",mapped.RowPitch);
                    mappingLogged = true;
                }
            } else if (!task.slot) {
                const size_t required=static_cast<size_t>(task.pitch) * task.h;
                if (task.bgra.capacity()<required) ++app.readbackCache.growth;
                task.bgra.resize(required);
                // staging 中未覆盖区域清零为黑边；JPEG 压缩忽略 alpha，无需逐像素写 255。
                const size_t rowBytes = static_cast<size_t>(stagingW) * 4;
                if (!padded) {
                    // 无黑边：整块拷贝，避免逐行 memset + 逐像素 alpha 开销。
                    const auto bytes = static_cast<size_t>(task.pitch) * task.h;
                    if (app.cfg.ndiReadbackPrefetch) ether_stream::copyNdiSurface(task.bgra.data(), mapped.pData, bytes);
                    else std::memcpy(task.bgra.data(), mapped.pData, bytes);
                } else {
                    for (UINT row = 0; row < static_cast<UINT>(task.h); ++row) {
                        unsigned char* dst = task.bgra.data() + static_cast<size_t>(row) * task.pitch;
                        bool inRows = (row >= dy && row < dy + ch);
                        if (inRows) {
                            memset(dst, 0, static_cast<size_t>(dx) * 4);
                            memcpy(dst + dx * 4, static_cast<const unsigned char*>(mapped.pData)
                                        + static_cast<size_t>(row) * mapped.RowPitch
                                        + static_cast<size_t>(dx) * 4,
                                   static_cast<size_t>(cw) * 4);
                            memset(dst + (dx + cw) * 4, 0, static_cast<size_t>(rightPad) * 4);
                        } else {
                            memset(dst, 0, rowBytes);
                        }
                    }
                }
                ctx->Unmap(staging.Get(), 0);
            }
            const auto unmappedUs=steadyUs();
            task.unmappedUs=unmappedUs;
            if (!task.pendingCopy) addStat(app.readbackStat, unmappedUs - acquireUs);
            task.seq = app.frameSeq.fetch_add(1);

            task.format = srcDesc.Format;
            task.enqueueUs = steadyUs();
            const uint32_t seq = task.seq;
            bool pushed = false;
            if (lifecycle) guard.lockStart = steadyUs();
            {
                std::lock_guard<std::mutex> lk(app.queueMtx);
                if (lifecycle) guard.locked = steadyUs();
                if (!app.encodeRunning.load()) {
                    // The last acquire may complete after stop. Keep both the
                    // pending item and this cancellation out of loss counters.
                    ++app.cancelledOnStop;
                } else {
                    if (!app.queue.empty()) {
                        recycleBgra(app, std::move(app.queue.front().bgra));
                        app.queue.pop();
                        app.dropped.fetch_add(1);
                        app.replaced.fetch_add(1, std::memory_order_relaxed);
                    }
                    app.queue.push(std::move(task));
                    pushed = true;
                }
            }
            if (lifecycle) guard.unlocked = steadyUs();
            app.queueCv.notify_one();
            if (overlapUnmap && pushed && useMapping && readbackEvent.active())
                app.readbackPool.reclaim();
            if (pushed && g_latencyLog) {
                std::fprintf(g_latencyLog, "S,%u,%llu\n", seq,
                             static_cast<unsigned long long>(acquireUs));
                std::fflush(g_latencyLog);
            }
        }
    } catch (const std::exception& e) {
        {
            std::lock_guard<std::mutex> lk(app.errorMtx);
            app.captureError = e.what();
        }
        app.captureDone = true;
    }
    app.captureDone = true;
}

}  // anonymous namespace

void setSenderConfigPath(const std::wstring& p) { g_engineConfigOverrideW = p; }

int runSender(int argc, char* argv[]) {
    (void)argc; (void)argv;
    SetConsoleOutputCP(CP_UTF8);
    // In MCP diagnostics both workers stop cooperatively before closing.
    // Manual timing files retain periodic flushes for externally stopped runs.
    std::unique_ptr<char[]> timingBuffer;
    struct CloseTiming {
        ~CloseTiming() { if (g_dxjpTiming) std::fclose(std::exchange(g_dxjpTiming,nullptr)); }
    } closeTiming;
    App app;
    g_app = &app;
    SetConsoleCtrlHandler(ctrlHandler, TRUE);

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

    WSADATA wsa{};
    int wsaRc = WSAStartup(MAKEWORD(2, 2), &wsa);
    if (wsaRc != 0) {
        es::err::win32("WSAStartup(初始化网络)", wsaRc,
                       "确认 Winsock 正常，必要时重启电脑后重试。");
        return 1;
    }

    try {
        app.cfg = loadConfig();
        app.cfg.jpegHandoff=app.cfg.dxgiFineTimer && !app.cfg.fastWake &&
            !app.cfg.dxgiPerfCores && !app.cfg.dxgiSpareCore &&
            GetEnvironmentVariableW(L"LANSTREAM_JPEG_HANDOFF",nullptr,0) &&
            !GetEnvironmentVariableW(L"LANSTREAM_AUTO_REFRESH_CORE",nullptr,0) &&
            !GetEnvironmentVariableW(L"LANSTREAM_CAPTURE_GUARD",nullptr,0);
        if (app.cfg.dxgiFineTimer && !app.cfg.fastWake && !app.cfg.dxgiPerfCores &&
            !app.cfg.dxgiSpareCore && !app.cfg.jpegHandoff &&
            !GetEnvironmentVariableW(L"LANSTREAM_AUTO_REFRESH_CORE",nullptr,0) &&
            !GetEnvironmentVariableW(L"LANSTREAM_CAPTURE_GUARD",nullptr,0) &&
            GetEnvironmentVariableW(L"LANSTREAM_FLIP_AWARE",nullptr,0)) {
            const DWORD rc=app.hint.sample();
            es::err::log("[DXGI] flipHint error=%lu capture=%d encode=%d",rc,app.hint.capture,app.hint.encode);
        }
        // Do not override explicit CPU policies or change the default readback path.
        if (app.cfg.dxgiFineTimer && app.cfg.fps==240 && !app.cfg.fastWake &&
            !app.cfg.dxgiPerfCores && !app.cfg.dxgiSpareCore &&
            GetEnvironmentVariableW(L"LANSTREAM_AUTO_REFRESH_CORE",nullptr,0)) {
            ether_stream::RefreshCpu sample;
            DWORD_PTR selected=0;
            auto rc=sample.sample();
            const int cpu=sample.winner();
            if (rc==ERROR_SUCCESS && cpu>=0)
                rc=ether_stream::SpareCore::apply(selected,static_cast<unsigned>(cpu));
            es::err::log("[DXGI] autoRefreshCore cpu=%d hits=%u total=%u mask=0x%llx error=%lu",
                         cpu,cpu>=0?sample.votes[cpu]:0u,sample.total,
                         static_cast<unsigned long long>(selected),rc);
        }
        if (app.cfg.dxgiSpareCore) {
            DWORD_PTR selected=0;
            const DWORD rc=ether_stream::SpareCore::apply(selected);
            es::err::log("[DXGI] spareCore=%d mask=0x%llx error=%lu", rc==ERROR_SUCCESS,
                         static_cast<unsigned long long>(selected),rc);
            if (rc!=ERROR_SUCCESS)
                throw FatalError("当前 CPU 拓扑或进程限制不支持避开首个物理核心，请关闭 dxgi_spare_core 后重试。");
        }
        if (app.cfg.captureTrace) {
            const auto path = g_configPathW + L".capture.csv";
            g_dxjpTiming = _wfsopen(path.c_str(), L"w", _SH_DENYNO);
            if (!g_dxjpTiming) throw std::runtime_error("cannot open capture trace");
        } else {
            char* timing = nullptr;
            size_t len = 0;
            _dupenv_s(&timing, &len, "ETHER_DXJP_TIMING");
            if (timing && *timing) g_dxjpTiming = _fsopen(timing, "w", _SH_DENYNO);
            std::free(timing);
        }
        if (app.cfg.captureTrace) {
            timingBuffer.reset(new char[2*1024*1024]);
            std::setvbuf(g_dxjpTiming,timingBuffer.get(),_IOFBF,2*1024*1024);
        } else if (g_dxjpTiming) std::setvbuf(g_dxjpTiming,nullptr,_IOFBF,65536);
        app.screenshots.start(screenshot::settings(g_configPathW, "sender"), L"发送");
        const bool isUdp = app.cfg.isUdp();
        std::printf("[信息] 协议=%s\n", app.cfg.ndi ? "NDI High Bandwidth" :
                    isUdp ? "UDP(WiFi/路由器可用)" : "ETHER(需Npcap/网线直连)");
        if (app.cfg.ndi) {
            if (app.cfg.fps <= 0) throw FatalError("NDI 需要明确的帧率，请设置为 1–1000。");
            if (const char* error = app.ndi.open(app.cfg.ndiName.c_str())) throw FatalError(error);
            logLine("[信息] NDI 源=LanStream 裁剪=%d 帧率=%d", app.cfg.crop, app.cfg.fps);
        } else if (isUdp) {
            // UDP 路径：不加载 Npcap、不需要管理员。只解析目标 IP 与可选绑定网卡 IPv4。
            const std::string cfgName = es::err::wideToUtf8(g_configPathW);
            if (app.cfg.targetIp.empty()) {
                es::err::config(cfgName.c_str(), "Sender", "target_ip", "(空)",
                                "合法 IPv4，例如 192.168.1.20",
                                "回控制面板【1 配置向导】选【2 WiFi/路由器 UDP】重填对端 IP。");
                throw FatalError("UDP 模式必须配置 target_ip");
            }
            IN_ADDR targetAddr{};
            if (::inet_pton(AF_INET, app.cfg.targetIp.c_str(), &targetAddr) != 1) {
                es::err::config(cfgName.c_str(), "Sender", "target_ip", app.cfg.targetIp.c_str(),
                                "合法 IPv4，例如 192.168.1.20",
                                "回控制面板【1 配置向导】重填对端 IP；不要填主机名或空值。");
                throw FatalError("UDP 模式 target_ip 不是合法 IPv4");
            }
            unsigned ifIndex = 0;
            const bool phoneUdp = app.cfg.udpDxjp || (app.cfg.udpRaw && app.cfg.udpRawChunked);
            if (phoneUdp) app.cfg.adapterGuid.clear();
            app.bindIp = resolveAdapterIPv4(app.cfg.adapterGuid, cfgName, targetAddr, ifIndex);
            if (!app.cfg.adapterGuid.empty() && app.bindIp.empty()) {
                throw FatalError("UDP 绑定网卡失败：adapter_guid 未匹配到可用 IPv4 网卡");
            }
            if (!app.udp.open(app.bindIp, ifIndex, cfgName.c_str(), app.cfg.adapterGuid)) {
                throw FatalError("UDP 套接字初始化失败");
            }
            logLine("[信息] UDP 目标=%s:%u 封装=%s 分片=%u 字节/片",
                    app.cfg.targetIp.c_str(), static_cast<unsigned>(app.cfg.port),
                    app.cfg.udpDxjp ? "DXJP（另加 48B 头）" :
                    app.cfg.udpRaw && app.cfg.udpRawChunked ? "OBS UDP（固定 1024B，末包补零）" :
                    app.cfg.udpRawLimit && app.cfg.udpRaw ? "限长裸JPEG" :
                    app.cfg.udpRaw ? "裸JPEG(>60000B回退分片)" : "LSTR分片",
                    app.cfg.udpDxjp ? app.cfg.dxjpPayload : app.cfg.udpRaw && app.cfg.udpRawChunked ? 1024u : app.cfg.maxPayload);
            if (!app.cfg.udpDxjp && app.cfg.udpRaw && !app.cfg.udpRawChunked && app.cfg.udpRawLimit != 0) {
                logLine("[信息] 裸 JPEG 单包上限=%zu 字节，画质按帧大小自动调整，不回退 LSTR。",
                        app.cfg.udpRawLimit);
            }
            if (app.cfg.udpDxjp) logLine("[DXJP] JPEG sampling=%s", app.cfg.jpegDetail ? "4:4:0" : "4:2:0");
            logLine("[信息] 裁剪=%d 帧率=%d 画质=%d；按 Ctrl+C 退出",
                    app.cfg.crop, app.cfg.fps, app.cfg.quality);
        } else {
        app.dstMac = resolveTargetMac(app.cfg);

        Npcap& np = Npcap::instance();
        if (!np.ok()) {
            es::err::log("[错误] 对象=Npcap 加载 原因=%s"
                         "（常见：未安装 Npcap / wpcap.dll 不在 System32 / 无管理员权限）。"
                         "下一步：安装 Npcap 后以管理员身份重启控制面板；运行【6 一键诊断】。",
                         np.error() ? np.error() : "(未提供错误文本)");
            throw FatalError("Npcap 加载失败");
        }
        app.np = &np;
        char errbuf[256] = {};
        Npcap::pcap_if* devs = nullptr;
        if (np.findalldevs(&devs, errbuf) != 0 || !devs) {
            es::err::pcap("Npcap 枚举适配器", errbuf,
                          "以管理员运行；在服务中确认 Npcap Packet Driver 已启动；运行【6 一键诊断】。");
            throw FatalError("枚举 Npcap 适配器失败");
        }
        std::string guid = normalizeGuid(app.cfg.adapterGuid);
        std::string adapterName;
        std::string firstNonLoop;
        std::string best25g;
        logLine("[信息] Npcap 网卡列表：");
        for (auto* d = devs; d; d = d->next) {
            if (!d->name) continue;
            const char* desc = d->description ? d->description : "";
            bool loopback = (d->flags & 0x1) != 0;
            logLine("  %s  loopback=%d  desc=%s", d->name, loopback ? 1 : 0, desc);
            if (!guid.empty() && normalizeGuid(d->name).find(guid) != std::string::npos) {
                adapterName = d->name;
            }
            if (!loopback) {
                if (firstNonLoop.empty()) firstNonLoop = d->name;
                std::string dl = lower(desc);
                if (best25g.empty() && (dl.find("2.5") != std::string::npos ||
                                        dl.find("2,5") != std::string::npos)) {
                    best25g = d->name;
                }
            }
        }
        // 未配置 GUID 时自动选卡：按实际链路速率选最快且 Up 的网卡（不按描述）。
        // 必须在 freealldevs 之前调用，否则 devs 已释放（use-after-free）。
        // 先算 firstNonLoop/best25g 作为速率查询失败时的描述回退。
        std::string bySpeed;
        if (guid.empty()) bySpeed = fastestByLinkSpeed(devs);
        np.freealldevs(devs);
        if (guid.empty()) {
            if (!bySpeed.empty()) {
                adapterName = bySpeed;
                logLine("[信息] 按链路速率自动选择网卡：%s", adapterName.c_str());
            } else {
                adapterName = !best25g.empty() ? best25g : firstNonLoop;
                logLine("[警告] 无法查询链路速率，按描述回退选择网卡：%s", adapterName.c_str());
            }
        }
        // 显式配置的 GUID 找不到时绝不静默换卡：否则会用另一张网卡发包并产生误导性的 Win32 20。
        if (!guid.empty() && adapterName.empty()) {
            es::err::log("[错误] 对象=adapter_guid 当前值=%s 原因=配置的网卡不在 Npcap 网卡列表中（上方已打印可用列表）。"
                         "下一步：回控制面板选【1 配置向导】重选网卡；或把 config.ini [Sender] adapter_guid 改为上方列表中的 name；"
                         "也可删掉该键让程序自动选择 2.5G 网卡。",
                         app.cfg.adapterGuid.c_str());
            WSACleanup();
            return 1;
        }
        if (adapterName.empty()) {
            throw FatalError("未找到可用 Npcap 网卡。下一步：回控制面板选 1 配置向导重选网卡；"
                             "若列表为空，检查网线是否插好、网卡驱动是否正常、是否以管理员权限运行。"
                             "技术说明：AdapterGuid 是 config.ini 里标识网卡的编号。");
        }
        logLine("[信息] 使用网卡：%s", adapterName.c_str());
        app.srcMac = resolveLocalMac(adapterName);
        app.pcapHandle = np.open(adapterName.c_str(), 0,
                                 Npcap::kPromiscuous | Npcap::kNoCaptureLocal
                                 | Npcap::kMaxResponsiveness,
                                 1000, nullptr, errbuf);
        if (!app.pcapHandle) {
            es::err::pcap("Npcap 打开适配器", errbuf,
                          "确认以管理员运行；若网卡被其他抓包程序独占请关闭它们；运行【6 一键诊断】。");
            throw FatalError("打开 Npcap 适配器失败");
        }

        logLine("[信息] 源 MAC=%s 目标 MAC=%s 适配器=%s",
                macToString(app.srcMac).c_str(), macToString(app.dstMac).c_str(),
                adapterName.c_str());
        logLine("[信息] 裁剪=%d 帧率=%d 画质=%d 分片=%u 字节/片 上限=%d 片",
                app.cfg.crop, app.cfg.fps, app.cfg.quality,
                app.cfg.maxPayload, kMaxFragCount);
        logLine("[信息] 按 Ctrl+C 退出");
        } // else (ETHER 路径)
    } catch (const std::exception& e) {
        logLine("[错误] 发射端启动失败：%s", e.what());
        if (app.pcapHandle && app.np) app.np->close(app.pcapHandle);
        app.udp.close();
        WSACleanup();
        return 1;
    }
    winrt::handle surfaceStop;
    if (app.cfg.captureMode==4 || app.cfg.captureTrace || app.cfg.gpuBoost || app.cfg.dxgiFineTimer) {
        wchar_t name[80]{};
        swprintf_s(name,L"Local\\LanStream.SurfaceStop.%lu",GetCurrentProcessId());
        surfaceStop.attach(CreateEventW(nullptr,TRUE,FALSE,name));
        if (!surfaceStop) {
            logLine("[错误] 无法建立采集停止事件，请重新启动发射器。");
            app.udp.close();
            WSACleanup();
            return 1;
        }
    }
    app.encodeRunning = true;
    app.encodeThread = std::thread([]() {
        if (g_app->hint.encode>=0)
            es::err::log("[DXGI] flipHint encode=%d",int(ether_stream::FlipHint::apply(g_app->hint.encode)));
        if (g_app->cfg.jpegHandoff) handoffPriority(true);
        if (g_app->cfg.fastWake) {
            const BOOL ok=SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
            es::err::log("[Wake] encode=%d", ok && GetThreadPriority(GetCurrentThread())==THREAD_PRIORITY_ABOVE_NORMAL);
        }
        try {
            JpegCompressor jpeg;
            encodeLoop(*g_app, jpeg);
        } catch (const std::exception& e) {
            logLine("[错误] 编码线程异常：%s", e.what());
            g_app->encodeFailed = true;
        }
    });
    app.captureThread = std::thread(captureMain, std::ref(app));
    if (app.cfg.fastWake || app.cfg.ndiCaptureWake) {
        auto thread=app.captureThread.native_handle();
        const BOOL ok=SetThreadPriority(thread, THREAD_PRIORITY_ABOVE_NORMAL);
        es::err::log("[Wake] capture=%d", ok && GetThreadPriority(thread)==THREAD_PRIORITY_ABOVE_NORMAL);
    }

    while (!app.captureReady.load() && !app.captureDone.load() &&
           !app.quit.load() && !app.encodeFailed.load()) {
        if (surfaceStop && WaitForSingleObject(surfaceStop.get(),20)!=WAIT_TIMEOUT) app.quit=true;
        if (!surfaceStop) Sleep(20);
    }

    auto lastTime = std::chrono::steady_clock::now();
    uint64_t lastFrames = 0;
    uint64_t prevReadbackUs = 0, prevReadbackCnt = 0;
    uint64_t prevQueueUs = 0, prevQueueCnt = 0;
    uint64_t prevEncodeUs = 0, prevEncodeCnt = 0;
    uint64_t prevSendUs = 0, prevSendCnt = 0;
    uint64_t prevCapUs = 0, prevCapCnt = 0;
    uint64_t prevJitUs = 0, prevJitCnt = 0;
    bool lowFpsHintLogged = false;
    ether_stream::CaptureRateMonitor captureRate;
    // Sample on the stats thread only. No ETW on the frame path, no elevation.
    unsigned attempts=0;
    ULONGLONG nextSample=GetTickCount64()+400;
    auto stageAvgUs = [](uint64_t us, uint64_t cnt, uint64_t pUs, uint64_t pCnt) -> uint64_t {
        uint64_t dUs = us >= pUs ? us - pUs : 0;
        uint64_t dCnt = cnt >= pCnt ? cnt - pCnt : 0;
        return dCnt ? dUs / dCnt : 0;
    };
    while (!app.quit.load() && !app.captureDone.load() && !app.encodeFailed.load()) {
        if (surfaceStop) {
            if (WaitForSingleObject(surfaceStop.get(),100)!=WAIT_TIMEOUT) {
                app.quit=true;
                break;
            }
        } else Sleep(100);
        if((app.cfg.ndiAutoWake || app.cfg.ndiWorkerWake) && attempts<2 && GetTickCount64()>=nextSample) {
            nextSample=GetTickCount64()+1000;
            if(app.ndi.connections()>0 && app.sentFrames.load()>=8) {
                if(!attempts && app.cfg.ndiWorkerWake)
                    app.workerProbe.arm(app.captureTid.load(),GetThreadId(app.encodeThread.native_handle()));
                if(!app.cfg.ndiAutoWake) { attempts=2; continue; }
                ++attempts;
                DWORD tid=0,share=0,rc=ERROR_NOT_ENOUGH_MEMORY;
                try { rc=automation::NdiIoSample(GetCurrentProcessId()).select(tid,share); }
                catch(...) {}
                if(rc!=ERROR_NOT_FOUND) attempts=2;
                nextSample=GetTickCount64()+3000;
                bool ok=false;
                if(!rc){
                    HANDLE thread=OpenThread(THREAD_QUERY_INFORMATION|THREAD_SET_INFORMATION,FALSE,tid);
                    if(thread){
                        if(GetProcessIdOfThread(thread)==GetCurrentProcessId()){
                            const int old=GetThreadPriority(thread);
                            ok=(old==THREAD_PRIORITY_ABOVE_NORMAL || (old==THREAD_PRIORITY_NORMAL &&
                                SetThreadPriority(thread,THREAD_PRIORITY_ABOVE_NORMAL))) &&
                                GetThreadPriority(thread)==THREAD_PRIORITY_ABOVE_NORMAL;
                        }
                        CloseHandle(thread);
                    }
                }
                es::err::log("[NDI] autoWake=%d tid=%lu share=%lu sampleError=%lu",int(ok),tid,share,rc);
            }
        }
        auto now = std::chrono::steady_clock::now();
        double elapsed = std::chrono::duration<double, std::milli>(now - lastTime).count();
        if (elapsed >= kStatsIntervalMs) {
            uint64_t frames = app.sentFrames.load();
            uint64_t framesDelta = frames - lastFrames;
            double fps = framesDelta * 1000.0 / elapsed;

            uint64_t rbUs = app.readbackStat.us.load(), rbCnt = app.readbackStat.cnt.load();
            uint64_t quUs = app.queueStat.us.load(), quCnt = app.queueStat.cnt.load();
            uint64_t enUs = app.encodeStat.us.load(), enCnt = app.encodeStat.cnt.load();
            uint64_t seUs = app.sendStat.us.load(), seCnt = app.sendStat.cnt.load();
            uint64_t capUs = app.captureStat.us.load(), capCnt = app.captureStat.cnt.load();
            uint64_t jitUs = app.captureJitterStat.us.load(), jitCnt = app.captureJitterStat.cnt.load();
            uint64_t rbAvg = stageAvgUs(rbUs, rbCnt, prevReadbackUs, prevReadbackCnt);
            uint64_t quAvg = stageAvgUs(quUs, quCnt, prevQueueUs, prevQueueCnt);
            uint64_t enAvg = stageAvgUs(enUs, enCnt, prevEncodeUs, prevEncodeCnt);
            uint64_t seAvg = stageAvgUs(seUs, seCnt, prevSendUs, prevSendCnt);
            uint64_t capAvg = stageAvgUs(capUs, capCnt, prevCapUs, prevCapCnt);
            uint64_t jitAvg = stageAvgUs(jitUs, jitCnt, prevJitUs, prevJitCnt);
            std::string transferStat = app.cfg.ndi
                ? "NDI连接=" + std::to_string(app.ndi.connections())
                : "已发字节=" + std::to_string(app.wireBytes.load());
            if (app.cfg.captureMode == 0 && capCnt >= prevCapCnt) {
                const auto sample = captureRate.observe(static_cast<unsigned>(app.cfg.fps),
                    capCnt - prevCapCnt, framesDelta, elapsed);
                if (sample.spanMs) {
                    transferStat += " 采集统计=" + std::to_string(sample.inputTenths) + "," +
                        std::to_string(sample.spanMs) + "," + std::to_string(sample.state) + "," +
                        std::to_string(sample.tryFps);
                }
            }
            logLine("[统计] FPS=%.1f 读回=%lluus 排队=%lluus 编码=%lluus 发送=%lluus 采集间隔=%lluus 抖动=%lluus %s 跳过=%llu 丢帧=%llu 纯指针=%llu 桌面合并=%llu 排队覆盖=%llu 防合并等待=%llu 预测等待=%llu 预测直取=%llu",
                    fps,
                    static_cast<unsigned long long>(rbAvg),
                    static_cast<unsigned long long>(quAvg),
                    static_cast<unsigned long long>(enAvg),
                    static_cast<unsigned long long>(seAvg),
                    static_cast<unsigned long long>(capAvg),
                    static_cast<unsigned long long>(jitAvg),
                    transferStat.c_str(),
                    static_cast<unsigned long long>(app.skipped.load()),
                    static_cast<unsigned long long>(app.dropped.load()),
                    static_cast<unsigned long long>(app.dxgiPointerOnly.load(std::memory_order_relaxed)),
                    static_cast<unsigned long long>(app.dxgiMerged.load(std::memory_order_relaxed)),
                    static_cast<unsigned long long>(app.replaced.load(std::memory_order_relaxed)),
                    static_cast<unsigned long long>(app.mergeWaits.load(std::memory_order_relaxed)),
                    static_cast<unsigned long long>(app.predictionWaits.load(std::memory_order_relaxed)),
                    static_cast<unsigned long long>(app.predictionBypasses.load(std::memory_order_relaxed)));
            if (!lowFpsHintLogged && app.cfg.fps > 0 &&
                fps < app.cfg.fps * 0.75 && capAvg >= 10000) {
                logLine("[提示] 采集间隔较长（平均 %lluus）。先看画面是否持续更新。"
                        "若鼠标移动时桌面合并数持续增加，请对比指定窗口采集。",
                        static_cast<unsigned long long>(capAvg));
                lowFpsHintLogged = true;
            } else if (lowFpsHintLogged && fps >= app.cfg.fps * 0.90) {
                logLine("[信息] 采集帧率已恢复");
                lowFpsHintLogged = false;
            }
            lastTime = now;
            lastFrames = frames;
            prevReadbackUs = rbUs; prevReadbackCnt = rbCnt;
            prevQueueUs = quUs; prevQueueCnt = quCnt;
            prevEncodeUs = enUs; prevEncodeCnt = enCnt;
            prevSendUs = seUs; prevSendCnt = seCnt;
            prevCapUs = capUs; prevCapCnt = capCnt;
            prevJitUs = jitUs; prevJitCnt = jitCnt;
        }
    }

    if (app.captureDone.load()) {
        std::string err;
        {
            std::lock_guard<std::mutex> lk(app.errorMtx);
            err = app.captureError;
        }
        if (!err.empty()) logLine("[错误] 采集线程退出：%s", err.c_str());
    }

    const bool failed = app.encodeFailed.load() || (!app.quit.load() && app.captureDone.load());
    // 唤醒编码线程，并让采集线程提前离开等待/重试。
    app.quit = true;
    {
        // Guard the CV predicate with the waiter's mutex. Otherwise a stop
        // notification can race the transition from checking to waiting.
        std::lock_guard<std::mutex> lk(app.queueMtx);
        app.encodeRunning = false;
    }
    app.queueCv.notify_all();
    if (app.encodeThread.joinable()) app.encodeThread.join();

    // DXGI 采集线程每轮 Acquire 超时 16ms 并检查 quit，无需消息泵。
    if (app.captureThread.joinable()) app.captureThread.join();
    if (app.cfg.captureTrace && app.cfg.udpDxjp)
        es::err::log("[GPU] bgraCache spare=%llu growth=%llu",
                     static_cast<unsigned long long>(app.readbackCache.hitsFromSpare),
                     static_cast<unsigned long long>(app.readbackCache.growth));

    // A periodic snapshot can predate the last two seconds. Publish a distinct
    // final record only once both writers are gone. Never synthesize an FPS.
    if (!failed) {
        logLine("[停发统计] 跳过=%llu 丢帧=%llu 纯指针=%llu 桌面合并=%llu 排队覆盖=%llu 防合并等待=%llu 预测等待=%llu 预测直取=%llu 停发取消=%llu",
            static_cast<unsigned long long>(app.skipped.load()),
            static_cast<unsigned long long>(app.dropped.load()),
            static_cast<unsigned long long>(app.dxgiPointerOnly.load(std::memory_order_relaxed)),
            static_cast<unsigned long long>(app.dxgiMerged.load(std::memory_order_relaxed)),
            static_cast<unsigned long long>(app.replaced.load(std::memory_order_relaxed)),
            static_cast<unsigned long long>(app.mergeWaits.load(std::memory_order_relaxed)),
            static_cast<unsigned long long>(app.predictionWaits.load(std::memory_order_relaxed)),
            static_cast<unsigned long long>(app.predictionBypasses.load(std::memory_order_relaxed)),
            static_cast<unsigned long long>(app.cancelledOnStop + app.queue.size()));
    }

    if (app.pcapHandle && app.np) app.np->close(app.pcapHandle);
    app.udp.close();
    WSACleanup();
    logLine("[信息] 已退出");
    return failed ? 10 : 0;
}

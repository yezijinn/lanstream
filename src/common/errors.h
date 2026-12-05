// ether_stream/common/errors.h
// 用途：统一发送端/接收端错误与警告输出（明确对象 + 原因 + 下一步 + 热路径限频）。
// 入口：被 src/sender/sender.cpp 与 src/receiver/receiver.cpp 包含；调用 es::err::* 函数。
// 依赖：windows.h、winsock2.h、turbojpeg.h；不引入 Npcap SDK 头，错误文本由调用方取好传入。
// 配置节：不读取配置；调用方传入配置文件绝对路径、节名、键名、当前值、合法范围。
#pragma once

#ifndef ETHER_STREAM_ERRORS_H
#define ETHER_STREAM_ERRORS_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winsock2.h>
#include <turbojpeg.h>

#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <string>

namespace es {
namespace err {

// 热路径限频窗口，单位毫秒：首次立即打印，之后每 2000ms 最多一次（P0-1）。
constexpr long long kRateWindowMs = 2000;

struct RateState {
    std::atomic<long long> lastMs{0};               // 0 表示从未打印
    std::atomic<unsigned long long> suppressed{0};  // 窗口内被抑制次数
};

inline long long nowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

// 统一输出一行。fmt 为 UTF-8；使用 _vsnprintf_s 防止溢出。
inline void log(const char* fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(buf, sizeof(buf), _TRUNCATE, fmt, ap);
    va_end(ap);
    fputs(buf, stdout);
    fputc('\n', stdout);
    fflush(stdout);
}

// 热路径限频输出；返回 true 表示本次确实输出。
// 打印时附带“已抑制 N 次”，N 为上次输出以来被抑制的同类次数。
inline bool logRate(RateState& st, const char* fmt, ...) {
    const long long t = nowMs();
    long long last = st.lastMs.load(std::memory_order_relaxed);
    if (last != 0 && t - last < kRateWindowMs) {
        st.suppressed.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    if (!st.lastMs.compare_exchange_strong(last, t, std::memory_order_relaxed)) {
        st.suppressed.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    const unsigned long long n = st.suppressed.exchange(0, std::memory_order_relaxed);
    char body[1800];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(body, sizeof(body), _TRUNCATE, fmt, ap);
    va_end(ap);
    if (n) log("[抑制] 同类提示已抑制 %llu 次（每 2 秒最多一次）", n);
    log("%s", body);
    return true;
}

// HRESULT 常见符号名；未列出时标注“见 DXGI/Windows 头文件”，避免编造。
inline const char* hrSymbol(HRESULT hr) {
    // 符号名与 Windows Kits 10.0.26100.0\shared\winerror.h 逐一核对。
    switch (static_cast<unsigned>(hr)) {
        case 0x887A0001u: return "DXGI_ERROR_INVALID_CALL";
        case 0x887A0002u: return "DXGI_ERROR_NOT_FOUND";
        case 0x887A0004u: return "DXGI_ERROR_UNSUPPORTED";
        case 0x887A0005u: return "DXGI_ERROR_DEVICE_REMOVED";
        case 0x887A0006u: return "DXGI_ERROR_DEVICE_HUNG";
        case 0x887A0007u: return "DXGI_ERROR_DEVICE_RESET";
        case 0x887A0020u: return "DXGI_ERROR_DRIVER_INTERNAL_ERROR";
        case 0x887A0021u: return "DXGI_ERROR_NONEXCLUSIVE";
        case 0x887A0022u: return "DXGI_ERROR_NOT_CURRENTLY_AVAILABLE";
        case 0x887A0023u: return "DXGI_ERROR_REMOTE_CLIENT_DISCONNECTED";
        case 0x887A0026u: return "DXGI_ERROR_ACCESS_LOST";
        case 0x887A0027u: return "DXGI_ERROR_WAIT_TIMEOUT";
        case 0x887A0028u: return "DXGI_ERROR_SESSION_DISCONNECTED";
        case 0x887A002Au: return "DXGI_ERROR_CANNOT_PROTECT_CONTENT";
        case 0x8007000Eu: return "E_OUTOFMEMORY";
        case 0x80004005u: return "E_FAIL";
        default: return "见 DXGI/Windows 头文件";
    }
}

inline std::string wideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};  // 空串是合法输入（如留空的 adapter_guid），不可当转换失败。
    int n = ::WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return "(路径转换失败)";
    std::string s(static_cast<size_t>(n), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &s[0], n, nullptr, nullptr);
    s.resize(static_cast<size_t>(n - 1));  // 去掉结尾 NUL，避免越界写入
    return s;
}

// 配置错误：绝对路径 + 节 + 键 + 当前值 + 合法范围 + 下一步。
inline void config(const std::string& path, const char* section, const char* key,
                   const char* value, const char* range, const char* nextStep) {
    log("[错误] 配置文件=%s 节=[%s] 键=%s 当前值=%s 合法范围=%s。下一步：%s",
        path.c_str(), section, key, value, range, nextStep);
}

inline void config(const std::wstring& path, const char* section, const char* key,
                   const char* value, const char* range, const char* nextStep) {
    config(wideToUtf8(path), section, key, value, range, nextStep);
}

inline std::string win32Reason(DWORD code) {
    wchar_t* text = nullptr;
    DWORD n = ::FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                               FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code,
                               MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                               reinterpret_cast<LPWSTR>(&text), 0, nullptr);
    std::string reason = (n && text) ? wideToUtf8(std::wstring(text, n)) : std::string("系统未提供描述");
    // FormatMessage 的中文原文常以句号结尾；去掉尾部空白和句号，避免“。。下一步”。
    while (!reason.empty()) {
        const unsigned char last = static_cast<unsigned char>(reason.back());
        if (last == '\r' || last == '\n' || last == ' ' || last == '\t' || last == '.') {
            reason.pop_back();
            continue;
        }
        // UTF-8 中文句号 U+3002 = E3 80 82；只删除完整三字节序列。
        if (reason.size() >= 3 &&
            static_cast<unsigned char>(reason[reason.size() - 3]) == 0xE3 &&
            static_cast<unsigned char>(reason[reason.size() - 2]) == 0x80 &&
            static_cast<unsigned char>(reason[reason.size() - 1]) == 0x82) {
            reason.resize(reason.size() - 3);
            continue;
        }
        break;
    }
    if (text) ::LocalFree(text);
    return reason;
}

// Win32 错误：错误码 + FormatMessage 原文 + 常见原因 + 下一步。
inline void win32(const char* object, DWORD code, const char* nextStep) {
    log("[错误] 对象=%s Win32错误=%lu(0x%08lX) 原因=%s。下一步：%s",
        object, static_cast<unsigned long>(code), static_cast<unsigned long>(code),
        win32Reason(code).c_str(), nextStep);
}

// 从 pcap 错误文本尾部解析 "(N)" 数字作为 Win32 错误码，补充 FormatMessage 原文与常见原因。
// pcap 原文原样保留，避免 Npcap 把系统错误文本编码成 "???" 时丢失可诊断信息。
inline std::string pcapWin32Detail(const char* errText) {
    std::string s = errText ? errText : "(无错误文本)";
    size_t close = s.rfind(')');
    if (close == std::string::npos) return s;
    size_t open = s.rfind('(', close);
    if (open == std::string::npos || close <= open + 1) return s;
    std::string digits = s.substr(open + 1, close - open - 1);
    if (digits.empty() || digits.size() > 10) return s;
    unsigned long code = 0;
    for (size_t i = 0; i < digits.size(); ++i) {
        if (digits[i] < '0' || digits[i] > '9') return s;
        code = code * 10 + static_cast<unsigned long>(digits[i] - '0');
    }
    std::string reason = win32Reason(code);
    const char* cause = "设备未就绪 / 链路断开 / 驱动拒绝发送 / 网卡被占用";
    if (code == 20) cause = "设备未就绪或链路断开 / Npcap 驱动拒绝发包（常见于选错网卡或线缆未插）";
    else if (code == 5) cause = "拒绝访问（未以管理员运行）";
    else if (code == 1167) cause = "网卡未连接（链路断开）";
    return s + "；Win32错误=" + std::to_string(code) + " 系统含义=" + reason + " 常见原因=" + cause;
}

// HRESULT 错误：0x%08X + 符号名 + 原因 + 下一步。
inline void hresult(const char* object, HRESULT hr, const char* cause, const char* nextStep) {
    log("[错误] 对象=%s HRESULT=0x%08X 符号=%s 原因=%s。下一步：%s",
        object, static_cast<unsigned>(hr), hrSymbol(hr), cause, nextStep);
}

// pcap 错误：errText 由调用方通过 pcap_geterr 取得。
// 统一复用 pcapWin32Detail，使接收端 findalldevs/open/next_ex 与发送端 sendpacket
// 都带 Win32 码/系统含义/常见原因，避免 Npcap 把系统文本编码成 "???" 时无从诊断。
inline void pcap(const char* object, const char* errText, const char* nextStep) {
    std::string detail = pcapWin32Detail(errText);
    // detail 含 "(N)" 时已附链路层"常见原因"，此处不再重复；无码时用通用原因兜底。
    if (detail.find("常见原因") != std::string::npos) {
        log("[错误] 对象=%s pcap错误=%s。下一步：%s",
            object, detail.c_str(), nextStep);
    } else {
        log("[错误] 对象=%s pcap错误=%s。常见原因：未装 Npcap / 服务未启动 / 无管理员权限 /"
            " 网卡被占用。下一步：%s",
            object, detail.c_str(), nextStep);
    }
}

// Winsock 错误：WSA 码 + 系统含义 + 对象 + 下一步（WSA 码即 Win32 码，共用 win32Reason）。
// 调用方传 WSAGetLastError() 的返回值；WSA 错误与 Win32 共用同一编号空间。
inline void winsock(const char* object, int wsaCode, const char* nextStep) {
    log("[错误] 对象=%s WSA错误=%d(0x%08lX) 系统含义=%s。下一步：%s",
        object, wsaCode, static_cast<unsigned long>(static_cast<unsigned>(wsaCode)),
        win32Reason(static_cast<DWORD>(wsaCode)).c_str(), nextStep);
}

// JPEG 错误：帧序号 + 库文本 + 下一步。
inline void jpeg(unsigned int seq, const char* object, const char* detail, const char* nextStep) {
    log("[错误] 帧序号=%u 对象=%s 原因=%s。下一步：%s",
        seq, object, detail ? detail : "(库未提供文本)", nextStep);
}

} // namespace err
} // namespace es

#endif // ETHER_STREAM_ERRORS_H

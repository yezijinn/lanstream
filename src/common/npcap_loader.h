// ether_stream/common/npcap_loader.h
// 动态加载 wpcap.dll，避免依赖 Npcap SDK 头文件与 .lib。
// Npcap 运行时安装后系统目录即有 wpcap.dll。

#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cstdio>
#include <string>

class Npcap {
public:
    // --- 与 libpcap ABI 兼容的最小结构定义 ---
    struct pcap_t;
    struct timeval32 { long tv_sec; long tv_usec; };
    struct pkthdr { timeval32 ts; unsigned int caplen; unsigned int len; };
    struct pcap_if {
        pcap_if* next;
        char* name;
        char* description;
        void* addresses;
        unsigned int flags;
    };
    struct rmtauth { int type; char* username; char* password; };
    struct bpf_program;  // 不透明，仅用指针

    using fn_open = pcap_t* (*)(const char*, int, int, int, rmtauth*, char*);
    using fn_sendpacket = int (*)(pcap_t*, const unsigned char*, int);
    using fn_next_ex = int (*)(pcap_t*, pkthdr**, const unsigned char**);
    using fn_close = void (*)(pcap_t*);
    using fn_geterr = char* (*)(pcap_t*);
    using fn_findalldevs = int (*)(pcap_if**, char*);
    using fn_freealldevs = void (*)(pcap_if*);
    using fn_compile = int (*)(pcap_t*, bpf_program*, const char*, int, unsigned int);
    using fn_setfilter = int (*)(pcap_t*, bpf_program*);
    using fn_setmintocopy = int (*)(pcap_t*, int);  // 可选：降低抓包交付延迟

    static Npcap& instance() {
        static Npcap inst;
        return inst;
    }

    bool ok() const { return h_ && open && sendpacket && next_ex && close && findalldevs && freealldevs; }
    const char* error() const { return err_; }

    fn_open open = nullptr;
    fn_sendpacket sendpacket = nullptr;
    fn_next_ex next_ex = nullptr;
    fn_close close = nullptr;
    fn_geterr geterr = nullptr;
    fn_findalldevs findalldevs = nullptr;
    fn_freealldevs freealldevs = nullptr;
    fn_compile compile = nullptr;
    fn_setfilter setfilter = nullptr;
    fn_setmintocopy setmintocopy = nullptr;  // 旧版 wpcap.dll 无此导出，允许为空

    // 常用 flag
    static constexpr int kPromiscuous = 1;
    static constexpr int kNoCaptureLocal = 8;
    static constexpr int kMaxResponsiveness = 16;

private:
    Npcap() {
        wchar_t systemDir[MAX_PATH]{};
        const UINT len = ::GetSystemDirectoryW(systemDir, ARRAYSIZE(systemDir));
        if (len == 0 || len >= ARRAYSIZE(systemDir)) {
            snprintf(err_, sizeof(err_), "无法读取 Windows 系统目录（Win32 %lu）", ::GetLastError());
            return;
        }
        const std::wstring system(systemDir, len);
        constexpr DWORD search = LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32;
        h_ = ::LoadLibraryExW((system + L"\\Npcap\\wpcap.dll").c_str(), nullptr, search);
        if (!h_)
            h_ = ::LoadLibraryExW((system + L"\\wpcap.dll").c_str(), nullptr, search);
        if (!h_) {
            snprintf(err_, sizeof(err_), "Windows 系统目录中的 Npcap 无法加载（Win32 %lu）",
                     ::GetLastError());
            return;
        }
        open        = reinterpret_cast<fn_open>(GetProcAddress(h_, "pcap_open"));
        sendpacket  = reinterpret_cast<fn_sendpacket>(GetProcAddress(h_, "pcap_sendpacket"));
        next_ex     = reinterpret_cast<fn_next_ex>(GetProcAddress(h_, "pcap_next_ex"));
        close       = reinterpret_cast<fn_close>(GetProcAddress(h_, "pcap_close"));
        geterr      = reinterpret_cast<fn_geterr>(GetProcAddress(h_, "pcap_geterr"));
        findalldevs = reinterpret_cast<fn_findalldevs>(GetProcAddress(h_, "pcap_findalldevs"));
        freealldevs = reinterpret_cast<fn_freealldevs>(GetProcAddress(h_, "pcap_freealldevs"));
        compile     = reinterpret_cast<fn_compile>(GetProcAddress(h_, "pcap_compile"));
        setfilter   = reinterpret_cast<fn_setfilter>(GetProcAddress(h_, "pcap_setfilter"));
        // Npcap 1.10+ 才有；缺失不影响抓包，只影响交付延迟。
        setmintocopy = reinterpret_cast<fn_setmintocopy>(GetProcAddress(h_, "pcap_setmintocopy"));
        if (!ok()) {
            snprintf(err_, sizeof(err_), "wpcap.dll 缺少收发网卡所需的接口");
        }
    }
    ~Npcap() { if (h_) FreeLibrary(h_); }

    HMODULE h_ = nullptr;
    char err_[256] = {};
};

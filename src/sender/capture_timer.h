#pragma once
#include <windows.h>
#include <cstring>

namespace ether_stream {
// Win10 19044: finer ticks can reduce late timer wakes near a scan boundary.
// Native support and cross-process effects vary. No periodic wake thread,
// clock polling, changes to other processes or persistent OS settings.
class CaptureTimer final {
public:
    using Request = LONG (NTAPI*)(ULONG, BOOLEAN, PULONG);
    using Query = LONG (NTAPI*)(PULONG, PULONG, PULONG);
    static constexpr ULONG interval = 5000; // 100 ns units
    static constexpr bool eligible(unsigned hz, int fps) noexcept {
        return hz >= 165 && fps >= 165;
    }
    CaptureTimer() = default;
    CaptureTimer(const CaptureTimer&)=delete;
    CaptureTimer& operator=(const CaptureTimer&)=delete;
    ~CaptureTimer() { release(); }

    bool acquire(Query query, Request request) noexcept {
        if (release_) return true;
        ULONG coarsest=0, finest=0, now=0;
        if (!request || !query || query(&coarsest,&finest,&now)!=0 ||
            !finest || finest>interval || coarsest<interval) return false;
        // Own one request even if another application already has a matching
        // vote. Do not try to write back a stale snapshot of the system clock.
        if (request(interval,TRUE,&now)!=0) return false;
        release_=request;
        if (!now || now>interval) {
            release();
            return false;
        }
        return true;
    }
    bool acquire() noexcept {
        const auto dll=GetModuleHandleW(L"ntdll.dll");
        return dll && acquire(symbol<Query>(dll,"NtQueryTimerResolution"),
                              symbol<Request>(dll,"NtSetTimerResolution"));
    }
    bool active() const noexcept { return release_!=nullptr; }
    bool release() noexcept {
        if (!release_) return true;
        ULONG now=0;
        if (release_(interval,FALSE,&now)!=0) return false;
        release_=nullptr;
        return true;
    }
private:
    Request release_=nullptr;
    template<class T> static T symbol(HMODULE module, const char* name) noexcept {
        const auto addr=GetProcAddress(module,name);
        T value=nullptr;
        static_assert(sizeof(value)==sizeof(addr));
        std::memcpy(&value,&addr,sizeof(value));
        return value;
    }
};
}
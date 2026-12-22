#pragma once
#include <windows.h>
#include <tlhelp32.h>
#include <atomic>

// One short, in-process sample. A synchronous codec worker does most of
// its work inside send(), unlike capture, transport, or driver helpers.
// Never guess by creation order, TID, CPU index, DLL address or thread name.
class NdiWorkerProbe {
    struct Thread {
        HANDLE handle = nullptr;
        DWORD tid = 0;
        ULONG64 begin = 0, last = 0, inside = 0, outside = 0;
        unsigned hits = 0;
        bool valid = true;
    };
    Thread pool[32]{};
    unsigned count = 0, frames = 0;
    std::atomic<bool> active{false};

public:
    NdiWorkerProbe() = default;
    NdiWorkerProbe(const NdiWorkerProbe&) = delete;
    NdiWorkerProbe& operator=(const NdiWorkerProbe&) = delete;
    ~NdiWorkerProbe() {
        for (unsigned i=0;i<count;++i) CloseHandle(pool[i].handle);
    }

    // Called once by the stats thread, never enumerate on a frame boundary.
    void arm(DWORD capture, DWORD submitter) noexcept {
        if (!capture || !submitter || count) return;
        const DWORD owner = GetCurrentProcessId();
        HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD,0);
        if (snapshot == INVALID_HANDLE_VALUE) return;
        THREADENTRY32 entry{};
        entry.dwSize = sizeof(entry);
        bool complete = false;
        for (BOOL ok=Thread32First(snapshot,&entry);;ok=Thread32Next(snapshot,&entry)) {
            if (!ok) { complete=GetLastError()==ERROR_NO_MORE_FILES; break; }
            const DWORD tid=entry.th32ThreadID;
            if (entry.th32OwnerProcessID!=owner || tid==capture ||
                tid==submitter || tid==GetCurrentThreadId()) continue;
            HANDLE h=OpenThread(THREAD_QUERY_INFORMATION|THREAD_SET_INFORMATION,FALSE,tid);
            if (!h) continue;
            if (GetProcessIdOfThread(h)!=owner || GetThreadPriority(h)!=THREAD_PRIORITY_NORMAL) {
                CloseHandle(h);
                continue;
            }
            if (count==32) { CloseHandle(h); break; }
            pool[count++]={h,tid};
        }
        CloseHandle(snapshot);
        if (complete && count) active.store(true,std::memory_order_release);
    }
    bool begin() noexcept {
        if (!active.load(std::memory_order_acquire)) return false;
        for (unsigned i=0;i<count;++i) {
            Thread& t=pool[i];
            if (!t.valid) continue;
            t.valid=QueryThreadCycleTime(t.handle,&t.begin) && t.begin>=t.last;
            if (t.valid && frames) t.outside+=t.begin-t.last;
        }
        return true;
    }
    // Only called on the submit thread. Keep handles pinned until teardown.
    bool finish(DWORD& selected) noexcept {
        for (unsigned i=0;i<count;++i) {
            Thread& t=pool[i];
            if (!t.valid) continue;
            t.valid=QueryThreadCycleTime(t.handle,&t.last) && t.last>=t.begin;
            if (!t.valid) continue;
            const auto delta=t.last-t.begin;
            t.inside+=delta;
            if (delta>=100000) ++t.hits;
        }
        if (++frames!=32) return false;
        active.store(false,std::memory_order_release);
        Thread* best=nullptr;
        ULONG64 runner=0;
        for (unsigned i=0;i<count;++i) {
            Thread& t=pool[i];
            if (!t.valid) continue;
            if (!best || t.inside>best->inside) {
                if (best) runner=best->inside;
                best=&t;
            } else if (t.inside>runner) runner=t.inside;
        }
        selected=0;
        if (best && best->hits>=28 && best->inside/4>=best->outside &&
            best->inside/2>runner && GetThreadPriority(best->handle)==THREAD_PRIORITY_NORMAL &&
            SetThreadPriority(best->handle,THREAD_PRIORITY_ABOVE_NORMAL) &&
            GetThreadPriority(best->handle)==THREAD_PRIORITY_ABOVE_NORMAL)
            selected=best->tid;
        return true;
    }
};

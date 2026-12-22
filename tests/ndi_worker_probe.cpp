#define NOMINMAX
#include "../src/sender/ndi_worker_probe.h"
#include <cstdlib>
#include <thread>

// Exercise real cycle counters and priorities without any NDI or ETW permission.
void check(bool condition) { if (!condition) std::exit(1); }
struct Worker {
    HANDLE go = CreateEventW(nullptr,FALSE,FALSE,nullptr);
    HANDLE done = CreateEventW(nullptr,FALSE,FALSE,nullptr);
    std::atomic<bool> stop{false};
    std::thread thread;
    Worker():thread([this]{
        for (;;) {
            if (WaitForSingleObject(go,5000)!=WAIT_OBJECT_0 || stop) return;
            volatile unsigned v=1;
            for(unsigned i=0;i<300000;++i) v=v*1664525u+1013904223u;
            SetEvent(done);
        }
    }) {}
    void run() {
        SetEvent(go);
        check(WaitForSingleObject(done,5000)==WAIT_OBJECT_0);
    }
    ~Worker() {
        stop=true;
        SetEvent(go);
        thread.join();
        CloseHandle(go);
        CloseHandle(done);
    }
};

int main() {
    for (int mode=0;mode<3;++mode) {
        Worker first,other;
        NdiWorkerProbe probe;
        probe.arm(GetCurrentThreadId(),GetCurrentThreadId());
        DWORD selected=0;
        for(unsigned i=0;i<32;++i) {
            check(probe.begin());
            first.run();
            if (mode==1) other.run();
            check(probe.finish(selected)==(i==31));
            if (mode==2) first.run();
        }
        check(!probe.begin());
        check(selected==(mode==0?GetThreadId(first.thread.native_handle()):0));
        check(GetThreadPriority(other.thread.native_handle())==THREAD_PRIORITY_NORMAL);
    }
}

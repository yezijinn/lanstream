// cl /nologo /EHsc /W4 /WX /utf-8 /std:c++17 /O2 /MT tests\dxgi_merge_test.cpp
#include "../src/common/capture_counters.h"
#include "../src/sender/dxgi_merge_guard.h"
#include <cassert>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#ifdef NDEBUG
#error Assertions required
#endif

using ether_stream::DxgiMergeGuard;
using ether_stream::CaptureCounters;

static void replay(const char* file, bool trace=false, bool predict=true) {
    std::ifstream input(file);
    std::string row;
    std::getline(input,row);
    assert(row=="acquired,present,updates,mouse,shapeBytes,visible");
    DxgiMergeGuard guard;
    guard.configure(240,240,predict);
    CaptureCounters sample;
    unsigned armed=0;
    while (std::getline(input,row)) {
        std::istringstream in(row);
        uint64_t acquired, tick, mouse;
        unsigned updates;
        char c;
        assert(in>>acquired>>c>>tick>>c>>updates>>c>>mouse);
        sample.record(tick!=0,mouse!=0,updates);
        guard.observe(acquired,tick/10,mouse/10,updates);
        const auto us=guard.takeWaitUs(acquired);
        assert(us<=6250);
        if(!tick)assert(!us);
        if(trace) {
            const char* name="unarmed";
            switch(guard.action()) {
            case DxgiMergeGuard::Action::Predicted:name="predicted";break;
            case DxgiMergeGuard::Action::Bypass:name="direct";break;
            case DxgiMergeGuard::Action::Fixed:name=predict?"fallback":"fixed";break;
            default:break;
            }
            if(tick)std::printf("%llu,%s,%llu\n",acquired,name,us);
        }
        if(us)++armed;
        assert(!guard.takeWaitUs(acquired));
    }
    assert(input.eof());
    if(trace)return;
    std::printf("raw pointer=%llu merged=%llu eligible=%u\n",
        static_cast<unsigned long long>(sample.pointerOnly),
        static_cast<unsigned long long>(sample.merged),armed);
}

static uint64_t activate(DxgiMergeGuard& guard, unsigned rate) {
    const uint64_t step=(1000000+rate/2)/rate;
    uint64_t t=123456789000;
    for(unsigned i=0;i<8;i++) {
        t+=step;
        guard.observe(t+20,t,0,1);
        assert(!guard.takeWaitUs(t+250));
    }
    guard.observe(t+step,0,t+step,0);
    assert(!guard.takeWaitUs(t+step));
    t+=2*step;
    guard.observe(t+90,t,0,2);
    return t;
}

int main(int argc,char** argv) {
    // Optional trace of the decisions before subtracting ReleaseFrame time.
    // Feed the captured 10 MHz QPC timestamps, never a live input device.
    if (argc==3 && (std::string(argv[1])=="--predict" || std::string(argv[1])=="--fixed")) {
        replay(argv[2],true,std::string(argv[1])=="--predict");
        return 0;
    }
    CaptureCounters c;
    c.record(false,false,0);
    c.record(false,true,0);
    c.record(true,true,3);
    assert(c.pointerOnly==1 && c.merged==2 && !c.valid);
    const std::wstring prefix=L"[统计] FPS=240.0 跳过=8 丢帧=5 纯指针=4 桌面合并=2 排队覆盖=1 防合并等待=";
    assert(!c.update(prefix));
    assert(!c.update(prefix+L"23 预测等待=4"));
    assert(c.update(prefix+L"23 预测等待=4 预测直取=17") && c.valid && c.skipped==8 && c.dropped==5 && c.pointerOnly==4 &&
           c.merged==2 && c.replaced==1 && c.mergeWaits==23 && c.predictionWaits==4 && c.predictionBypasses==17);
    for(auto bad:{L"-2", L"1a", L"+1", L"18446744073709551616"})
        assert(!c.update(prefix+L"23 预测等待=4 预测直取="+bad) && c.mergeWaits==23 && c.predictionWaits==4 && c.predictionBypasses==17);
    for (const auto hz : {144u,165u,200u,240u,360u,480u}) {
        DxgiMergeGuard g;
        g.configure(hz,hz-1);
        assert(!g.enabled());
        g.configure(hz,hz);
        assert(g.enabled());
        const uint64_t step=(1000000+hz/2)/hz;
        uint64_t t=activate(g,hz);
        auto wait=g.takeWaitUs(t+350);
        assert(wait>step-350 && wait<=step+600-350);
        assert(!g.takeWaitUs(t+350));
        g.observe(t+step+200,t+step,0,1);
        assert(!g.takeWaitUs(t+3*step));
        for(unsigned i=2;i<64;i++)g.observe(t+i*step+200,t+i*step,0,1);
        assert(!g.takeWaitUs(t+64*step));
        g.configure(hz,hz);
        t=activate(g,hz);
        g.observe(t+150,t-10,t,1);
        assert(!g.takeWaitUs(t+150));
        g.configure(hz,hz);
        t=activate(g,hz);
        g.observe(t+step*6,t+step*6-5,t+step*6,2);
        assert(!g.takeWaitUs(t+step*6));
        g.configure(hz,hz);
        t=activate(g,hz);
        g.configure(0,0);
        assert(!g.enabled() && !g.takeWaitUs(t));
    }
    // A regular pointer update every other refresh should only block one phase.
    DxgiMergeGuard regular;
    regular.configure(240,240,true);
    uint64_t t=activate(regular,240);
    for (unsigned i=0;i<24;i++) {
        t+=4167;
        regular.observe(t+100,t,i%2 ? 0 : t,1);
        const auto wait=regular.takeWaitUs(t+250);
        if(i>16)assert((i%2!=0)==(wait!=0));
    }
    regular.observe(t+4250,t+4167,t+10000,1); // future pointer is ignored
    assert(!regular.takeWaitUs(t+4367));
    using Action = DxgiMergeGuard::Action;
    for (unsigned hz : {144u,165u,200u,240u,360u,480u}) {
        const uint64_t step = (1000000+hz/2)/hz;
        for (bool predict : {false,true}) {
            DxgiMergeGuard g;
            g.configure(hz,hz-1,predict);
            assert(!g.enabled());
            g.configure(hz,hz,predict);
            t=activate(g,hz);
            assert(g.action()==Action::Fixed);
            for (int i=0;i<40;++i) {
                t+=step;
                g.observe(t+100,t,i%2 ? 0 : t,1);
                auto delay=g.takeWaitUs(t+200);
                assert(!g.takeWaitUs(t+200) && delay<step+step/2);
                if(i<18)continue;
                if(!predict)assert(g.action()==Action::Fixed && delay);
                else if (i%2)assert(g.action()==Action::Predicted && delay>step-200);
                else assert(g.action()==Action::Bypass && !delay);
            }
            g.observe(t+200000,0,0,0);
            assert(!g.takeWaitUs(t+200001) && g.action()==Action::None);
            g.configure(0,0);
            assert(!g.enabled() && g.action()==Action::None);
        }
    }
    // Dense pointer updates cannot be extrapolated beyond one update.
    regular.configure(240,240,true);
    t=activate(regular,240);
    for(int i=0;i<20;++i) {
        regular.observe(t+2000,0,t+1900,0);
        assert(!regular.takeWaitUs(t+2010));
        t+=4167;
        regular.observe(t+10,t,t,1);
        assert(regular.action()==Action::Fixed);
    }
    // P2 uses cursor time to classify risk, but schedules against image phase.
    // A single late timestamp adjusts the estimate by only 1/8. The actual
    // image timestamp still bounds the maximum delay when it arrives early.
    for (const int drift : {0, 800, -800}) {
        DxgiMergeGuard phase;
        phase.configure(240,240,true);
        t=activate(phase,240);
        for(unsigned i=0;i<24;++i) {
            t+=4167;
            phase.observe(t+100,t,i%2 ? 0 : t,1);
            const auto delay=phase.takeWaitUs(t+200);
            if(i==23)assert(phase.action()==Action::Predicted && delay==4800);
        }
        t+=4167;
        phase.observe(t+100,t,t,1);
        assert(phase.action()==Action::Bypass && !phase.takeWaitUs(t+200));
        t+=4167;
        const uint64_t stamp=drift<0?t-800:t+static_cast<unsigned>(drift);
        phase.observe(t+900,stamp,0,1);
        const uint64_t expected=drift==800 ? 4100 : drift<0 ? 3408 : 4000;
        assert(phase.action()==Action::Predicted && phase.takeWaitUs(t+1000)==expected);
        assert(!phase.takeWaitUs(t+1000));
        phase.configure(240,240,true);
        phase.observe(t+5000,t+4167,t+4167,1);
        assert(phase.action()==Action::None && !phase.takeWaitUs(t+5100));
    }
    for(int i=1;i<argc;++i)replay(argv[i]);
    std::puts("DXGI counter and timing checks passed");
}

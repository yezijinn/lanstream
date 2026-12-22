#include "../src/sender/flip_hint.h"
#include <cassert>
#include <cstdio>

int main() {
    using namespace ether_stream;
    RefreshCpu s;
    s.total=36; s.votes[3]=36; s.flipTotal=35; s.flips[4]=35;
    SYSTEM_CPU_SET_INFORMATION rows[12]{};
    for (unsigned i=0;i<12;i++){
        auto& r=rows[i];
        r.Type=CpuSetInformation; r.Size=sizeof(r);
        r.CpuSet.LogicalProcessorIndex=BYTE(i);
        r.CpuSet.CoreIndex=BYTE(i/2);
        r.CpuSet.EfficiencyClass=i<10?1:0;
    }
    FlipHint hint;
    auto test=[&]{return hint.select(reinterpret_cast<const BYTE*>(rows),sizeof(rows),4095,s);};
    assert(!test() && hint.capture==8 && hint.encode==6);
    rows[8].CpuSet.Parked=1;
    assert(!test() && hint.capture==9);
    rows[8].CpuSet.Allocated=1;
    assert(!test() && hint.capture==6 && hint.encode==0);
    rows[0].CpuSet.Allocated=1;
    assert(test() && hint.capture==-1 && hint.encode==-1);
    rows[0].CpuSet.Allocated=0;
    s.flipTotal=15;
    assert(test());
    s.flipTotal=35;
    rows[0].CpuSet.Group=1;
    assert(test());
    assert(!FlipHint::apply(-1));
    RefreshCpu f; f.trackFlip=true;
    EVENT_RECORD event{};
    event.UserContext=&f;
    event.EventHeader.ProviderId=RefreshCpu::provider;
    event.EventHeader.EventDescriptor.Id=266;
    event.EventHeader.EventDescriptor.Version=1;
    event.UserDataLength=60;
    event.BufferContext.ProcessorIndex=5;
    RefreshCpu::event(&event);
    assert(f.flipTotal==1 && f.flips[5]==1 && !f.total);
    event.UserDataLength=59;
    RefreshCpu::event(&event);
    assert(f.flipTotal==1);
    std::puts("flip hint checks OK");
}

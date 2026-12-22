#include "../src/sender/capture_cpu.h"
#include <cstdio>
#include <cstdlib>

using ether_stream::CaptureCpu;
using Entry=SYSTEM_CPU_SET_INFORMATION;
static void check(bool result) { if (!result) std::abort(); }
static Entry cpu(BYTE number,BYTE core,BYTE rank) {
    Entry x{};
    x.Type=CpuSetInformation;
    x.Size=sizeof(x);
    x.CpuSet.Id=100+number;
    x.CpuSet.LogicalProcessorIndex=number;
    x.CpuSet.CoreIndex=core;
    x.CpuSet.EfficiencyClass=rank;
    return x;
}

int main() {
    Entry list[]={cpu(0,0,0),cpu(3,2,1),cpu(1,1,1),cpu(2,1,1)};
    CaptureCpu::Ids ids{};
    ULONG count=0;
    auto select=[&](DWORD_PTR mask,size_t bytes=4*sizeof(Entry)) {
        return CaptureCpu::select(reinterpret_cast<const BYTE*>(list),bytes,mask,ids,count);
    };
    check(select(15)==0 && count==3 && ids[0]==101 && ids[2]==103);
    check(select(7)==ERROR_NOT_SUPPORTED); // only one fast physical core
    check(select(14)==ERROR_NOT_SUPPORTED); // uniform after restrictions
    check(select(15,sizeof(list)-1)==ERROR_INVALID_DATA);
    list[0].CpuSet.EfficiencyClass=1;
    check(select(15)==ERROR_NOT_SUPPORTED);
    list[0].CpuSet.EfficiencyClass=0;
    list[1].CpuSet.Allocated=1;
    check(select(15)==ERROR_NOT_SUPPORTED);
    list[1].CpuSet.AllocatedToTargetProcess=1;
    check(select(15)==0 && count==3);
    list[2].CpuSet.Group=1;
    check(select(15)==ERROR_NOT_SUPPORTED);
    list[2].CpuSet.Group=0;
    list[2].CpuSet.LogicalProcessorIndex=2;
    check(select(15)==ERROR_INVALID_DATA);
    list[2].CpuSet.LogicalProcessorIndex=1;
    list[2].Size=0;
    check(select(15)==ERROR_INVALID_DATA);
    ULONG selected=0;
    const DWORD error=CaptureCpu::apply(selected);
    std::printf("10 topology checks OK, local thread selected=%lu error=%lu\n",selected,error);
}

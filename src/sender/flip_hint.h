#pragma once
#include "refresh_cpu.h"
#include <cstring>
#include <algorithm>

namespace ether_stream {
struct FlipHint {
    int capture=-1, encode=-1;
    DWORD select(const BYTE* data, size_t size, DWORD_PTR mask,const RefreshCpu& sample) noexcept {
        capture=encode=-1;
        const int irq=sample.winner();
        if (irq<0 || sample.flipTotal<16) return ERROR_INVALID_DATA;
        struct Core { unsigned load=0; int cpu=-1; bool skip=false; };
        Core cores[256]{};
        DWORD_PTR seen=0;
        BYTE top=0;
        while (size) {
            SYSTEM_CPU_SET_INFORMATION item{};
            std::memcpy(&item,data,(std::min)(size,sizeof(item)));
            if (item.Size<sizeof(item) || item.Size>size) return ERROR_INVALID_DATA;
            data+=item.Size; size-=item.Size;
            if (item.Type!=CpuSetInformation) continue;
            const auto& c=item.CpuSet;
            unsigned i=c.LogicalProcessorIndex;
            if (c.Group || i>=8*sizeof(mask) || (seen & (DWORD_PTR(1)<<i))) return ERROR_NOT_SUPPORTED;
            seen |= DWORD_PTR(1)<<i;
            if (c.EfficiencyClass>top) {
                top=c.EfficiencyClass;
                for (auto& core:cores) core.cpu=-1;
            }
            Core& x=cores[c.CoreIndex];
            x.load+=sample.flips[i]+sample.votes[i];
            if (int(i)==irq || c.Allocated) x.skip=true;
            if (!c.Parked && c.EfficiencyClass==top && x.cpu<0) x.cpu=int(i);
        }
        if (seen!=mask || !(mask & (DWORD_PTR(1)<<irq))) return ERROR_INVALID_DATA;
        unsigned first=~0u,second=~0u,available=0;
        for (auto& x:cores) {
            if(x.skip || x.cpu<0 || x.load*5>sample.flipTotal) continue;
            ++available;
            if(x.load<=first) {
                second=first; encode=capture; first=x.load; capture=x.cpu;
            } else if (x.load<=second) { second=x.load; encode=x.cpu; }
        }
        if (available>=2) return ERROR_SUCCESS;
        capture=encode=-1;
        return ERROR_NOT_SUPPORTED;
    }
    DWORD sample() noexcept {
        const auto proc=GetCurrentProcess();
        DWORD_PTR allowed=0,system=0;
        ULONG n=0;
        if (GetActiveProcessorGroupCount()!=1 || !GetProcessAffinityMask(proc,&allowed,&system) ||
            allowed!=system || !GetProcessDefaultCpuSets(proc,nullptr,0,&n) || n)
            return ERROR_NOT_SUPPORTED;
        RefreshCpu s;
        s.trackFlip=true;
        DWORD rc=s.sample();
        if(rc) return rc;
        alignas(SYSTEM_CPU_SET_INFORMATION) BYTE rows[8192]{};
        if (!GetSystemCpuSetInformation(reinterpret_cast<PSYSTEM_CPU_SET_INFORMATION>(rows),
            sizeof(rows),&n,proc,0)) return GetLastError();
        return n<=sizeof(rows) ? select(rows,n,allowed,s) : ERROR_INVALID_DATA;
    }
    static bool apply(int cpu) noexcept {
        if (cpu<0 || cpu>=64) return false;
        ULONG n=0;
        if(!GetThreadSelectedCpuSets(GetCurrentThread(),nullptr,0,&n) || n) return false;
        PROCESSOR_NUMBER hint{0,static_cast<BYTE>(cpu),0};
        return SetThreadIdealProcessorEx(GetCurrentThread(),&hint,nullptr)!=0;
    }
};
}

#pragma once
#include <windows.h>
#include <memory>
#include <new>

namespace ether_stream {

// Experiment for machines where display interrupts concentrate on CPU 0.
// Only the standalone sender process is eligible. Never change IRQ routing.
struct SpareCore {
    static DWORD_PTR choose(const SYSTEM_LOGICAL_PROCESSOR_INFORMATION* rows, DWORD count,
                            DWORD_PTR allowed, DWORD_PTR system, unsigned cpu=0) noexcept {
        if (cpu >= sizeof(DWORD_PTR)*8 || allowed != system) return 0;
        DWORD_PTR seen=0, first=0;
        unsigned other=0;
        for (DWORD i=0; i<count; ++i) {
            if (rows[i].Relationship != RelationProcessorCore) continue;
            const auto mask=rows[i].ProcessorMask;
            if (!mask || (seen & mask)) return 0;
            seen |= mask;
            if (mask & (DWORD_PTR(1)<<cpu)) first=mask;
            else ++other;
        }
        return seen==system && first && other>=6 ? allowed & ~first : 0;
    }

    // Called once in --engine sender before starting the capture pipeline.
    // This process exits on stop. Never expand a mask supplied by its parent.
    static DWORD apply(DWORD_PTR& selected, unsigned cpu=0) noexcept {
        selected=0;
        if (GetActiveProcessorGroupCount()!=1) return ERROR_NOT_SUPPORTED;
        const HANDLE self=GetCurrentProcess();
        ULONG assigned=0;
        if (!GetProcessDefaultCpuSets(self,nullptr,0,&assigned) || assigned)
            return ERROR_ALREADY_ASSIGNED;
        DWORD bytes=0;
        if (GetLogicalProcessorInformation(nullptr,&bytes) || GetLastError()!=ERROR_INSUFFICIENT_BUFFER ||
            !bytes || bytes>1024*1024) return ERROR_INVALID_DATA;
        using Row=SYSTEM_LOGICAL_PROCESSOR_INFORMATION;
        if (bytes%sizeof(Row)) return ERROR_INVALID_DATA;
        std::unique_ptr<Row[]> rows(new(std::nothrow) Row[bytes/sizeof(Row)]);
        if (!rows) return ERROR_OUTOFMEMORY;
        if (!GetLogicalProcessorInformation(rows.get(),&bytes)) return GetLastError();
        DWORD_PTR before=0,system=0;
        if (!GetProcessAffinityMask(self,&before,&system)) return GetLastError();
        const auto mask=choose(rows.get(),static_cast<DWORD>(bytes/sizeof(Row)),before,system,cpu);
        if (!mask) return ERROR_NOT_SUPPORTED;
        if (!SetProcessAffinityMask(self,mask)) return GetLastError();
        if (!GetProcessAffinityMask(self,&selected,&system) || selected!=mask) {
            SetProcessAffinityMask(self,before);
            return ERROR_INVALID_DATA;
        }
        return ERROR_SUCCESS;
    }
};
}

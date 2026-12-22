#pragma once
#include <windows.h>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <memory>
#include <new>

namespace ether_stream {

// Restrict only a newly created capture thread on a simple hybrid topology.
// Do not override an existing subset, cross processor groups or pick a single
// "best" core. Include parked siblings so the OS may use them after unparking.
struct CaptureCpu {
    using Ids = std::array<ULONG, sizeof(DWORD_PTR)*8>;
    static DWORD select(const BYTE* data, size_t size, DWORD_PTR allowed,
                        Ids& ids, ULONG& count) noexcept {
        count = 0;
        BYTE low=255, high=0;
        std::array<bool,256> seen{};
        unsigned cores=0;
        DWORD_PTR logical=0;
        while (size) {
            if (size < offsetof(SYSTEM_CPU_SET_INFORMATION, CpuSet)) return ERROR_INVALID_DATA;
            SYSTEM_CPU_SET_INFORMATION item{};
            std::memcpy(&item, data, (std::min)(sizeof(item),size));
            if (item.Size>size || item.Size<offsetof(SYSTEM_CPU_SET_INFORMATION, CpuSet))
                return ERROR_INVALID_DATA;
            size-=item.Size;
            data+=item.Size;
            if (item.Type!=CpuSetInformation) continue;
            if (item.Size<sizeof(item)) return ERROR_INVALID_DATA;
            const auto& cpu=item.CpuSet;
            if (cpu.Group || cpu.LogicalProcessorIndex>=ids.size()) return ERROR_NOT_SUPPORTED;
            const auto bit=DWORD_PTR(1)<<cpu.LogicalProcessorIndex;
            if (logical & bit) return ERROR_INVALID_DATA;
            logical |= bit;
            if (!(allowed & bit) || (cpu.Allocated && !cpu.AllocatedToTargetProcess)) continue;
            if (cpu.EfficiencyClass<low) low=cpu.EfficiencyClass;
            if (cpu.EfficiencyClass>high) {
                high=cpu.EfficiencyClass;
                count=0;
                cores=0;
                seen.fill(false);
            }
            if (cpu.EfficiencyClass!=high) continue;
            if (!seen[cpu.CoreIndex]) {
                seen[cpu.CoreIndex]=true;
                ++cores;
            }
            ids[count++]=cpu.Id;
        }
        if (high<=low || cores<2) return ERROR_NOT_SUPPORTED;
        std::sort(ids.begin(),ids.begin()+count);
        if (std::adjacent_find(ids.begin(),ids.begin()+count)!=ids.begin()+count)
            return ERROR_INVALID_DATA;
        return ERROR_SUCCESS;
    }

    static DWORD apply(ULONG& selected) noexcept {
        selected=0;
        if (GetActiveProcessorGroupCount()!=1) return ERROR_NOT_SUPPORTED;
        const HANDLE process=GetCurrentProcess(), thread=GetCurrentThread();
        ULONG n=0;
        Ids readback{};
        if (!GetThreadSelectedCpuSets(thread,readback.data(),static_cast<ULONG>(readback.size()),&n))
            return GetLastError();
        if (n) return ERROR_ALREADY_ASSIGNED;
        if (!GetProcessDefaultCpuSets(process,readback.data(),static_cast<ULONG>(readback.size()),&n))
            return GetLastError();
        if (n) return ERROR_ALREADY_ASSIGNED;
        DWORD_PTR allowed=0, system=0;
        if (!GetProcessAffinityMask(process,&allowed,&system)) return GetLastError();
        ULONG size=0;
        if (!GetSystemCpuSetInformation(nullptr,0,&size,process,0) && GetLastError()!=ERROR_INSUFFICIENT_BUFFER)
            return GetLastError();
        if (!size || size>1024*1024) return ERROR_INVALID_DATA;
        std::unique_ptr<BYTE[]> data(new(std::nothrow) BYTE[size]);
        if (!data) return ERROR_OUTOFMEMORY;
        ULONG bytes=0;
        if (!GetSystemCpuSetInformation(reinterpret_cast<PSYSTEM_CPU_SET_INFORMATION>(data.get()),
                                        size,&bytes,process,0)) return GetLastError();
        if (bytes>size) return ERROR_INVALID_DATA;
        Ids ids{};
        ULONG count=0;
        const DWORD rc=select(data.get(),bytes,allowed,ids,count);
        if (rc!=ERROR_SUCCESS) return rc;
        if (!SetThreadSelectedCpuSets(thread,ids.data(),count)) return GetLastError();
        if (GetThreadSelectedCpuSets(thread,readback.data(),static_cast<ULONG>(readback.size()),&n) &&
            n==count) {
            std::sort(readback.begin(),readback.begin()+n);
            if (std::equal(ids.begin(),ids.begin()+count,readback.begin())) {
                selected=count;
                return ERROR_SUCCESS;
            }
        }
        if (!SetThreadSelectedCpuSets(thread,nullptr,0)) return GetLastError();
        return ERROR_INVALID_DATA;
    }
};
} // namespace ether_stream

#pragma once
#include <windows.h>
#include <evntrace.h>
#include <evntcons.h>
#include <thread>
#include <cwchar>
#include <cstddef>
#include "spare_core.h"

namespace ether_stream {
// Count VSyncInterrupt and optionally IndependentFlip by CPU. No payload, window or process ID is persisted.
struct RefreshCpu {
    bool trackFlip=false;
    unsigned flips[64]{}, flipTotal=0;
    unsigned votes[64]{}, total=0;
    bool invalid=false;
    static inline constexpr GUID provider =
        {0x802ec45a,0x1e99,0x4b83,{0x99,0x20,0x87,0xc9,0x82,0x77,0xba,0x9d}};
    static void WINAPI event(EVENT_RECORD* record) noexcept {
        const auto& h=record->EventHeader;
        if (h.ProviderId!=provider) return;
        auto& s=*static_cast<RefreshCpu*>(record->UserContext);
        const auto cpu=record->BufferContext.ProcessorIndex;
        if (s.trackFlip && h.EventDescriptor.Id==266 && h.EventDescriptor.Version==1 &&
            record->UserDataLength>=60) {
            if (cpu>=64 || s.flipTotal>=4096) { s.invalid=true; return; }
            ++s.flips[cpu];
            ++s.flipTotal;
            return;
        }
        if (h.EventDescriptor.Id!=181 || h.EventDescriptor.Version!=0 ||
            record->UserDataLength<20) return;
        if (cpu>=64 || s.total>=4096) { s.invalid=true; return; }
        ++s.votes[cpu];
        ++s.total;
    }
    int winner() const noexcept {
        if (invalid || total<24 || total>4096) return -1;
        for (int i=0;i<64;++i)
            if (votes[i]*10>=total*9) return i;
        return -1;
    }
    struct Session {
        struct Properties {
            EVENT_TRACE_PROPERTIES p{};
            wchar_t name[96]{};
        } props;
        TRACEHANDLE session=0;
        TRACEHANDLE reader=INVALID_PROCESSTRACE_HANDLE;
        ULONG stop() noexcept {
            const auto rc=ControlTraceW(session,nullptr,&props.p,EVENT_TRACE_CONTROL_STOP);
            if (!rc || rc==ERROR_WMI_INSTANCE_NOT_FOUND) session=0;
            return rc;
        }
        ~Session() {
            if (session) stop();
            if (reader!=INVALID_PROCESSTRACE_HANDLE) CloseTrace(reader);
        }
    };
    DWORD sample() noexcept {
        if (GetActiveProcessorGroupCount()!=1) return ERROR_NOT_SUPPORTED;
        Session s;
        auto& p=s.props.p;
        p.Wnode.BufferSize=sizeof(s.props);
        p.Wnode.Flags=WNODE_FLAG_TRACED_GUID;
        p.Wnode.ClientContext=1;
        p.LogFileMode=EVENT_TRACE_REAL_TIME_MODE;
        p.BufferSize=16;
        p.LoggerNameOffset=offsetof(Session::Properties,name);
        wchar_t name[96]{};
        swprintf_s(name,L"LanStreamRefresh-%lu",GetCurrentProcessId());
        TRACEHANDLE trace=0;
        DWORD rc=StartTraceW(&trace,name,&p);
        if (rc) return rc;
        s.session=trace;
        EVENT_TRACE_LOGFILEW log{};
        log.LoggerName=name;
        log.ProcessTraceMode=PROCESS_TRACE_MODE_EVENT_RECORD|PROCESS_TRACE_MODE_REAL_TIME|
                             PROCESS_TRACE_MODE_RAW_TIMESTAMP;
        log.Context=this;
        log.EventRecordCallback=event;
        s.reader=OpenTraceW(&log);
        if (s.reader==INVALID_PROCESSTRACE_HANDLE) return GetLastError();
        struct Filter { BOOLEAN include,reserved; USHORT count,ids[2]; };
        static_assert(offsetof(Filter,ids)==offsetof(EVENT_FILTER_EVENT_ID,Events));
        Filter filter{TRUE,0,static_cast<USHORT>(trackFlip?2:1),{181,266}};
        EVENT_FILTER_DESCRIPTOR fd{};
        fd.Ptr=reinterpret_cast<ULONGLONG>(&filter);
        fd.Size=trackFlip ? sizeof(filter) : sizeof(EVENT_FILTER_EVENT_ID);
        fd.Type=EVENT_FILTER_TYPE_EVENT_ID;
        ENABLE_TRACE_PARAMETERS args{};
        args.Version=ENABLE_TRACE_PARAMETERS_VERSION_2;
        args.EnableFilterDesc=&fd;
        args.FilterDescCount=1;
        rc=EnableTraceEx2(trace,&provider,EVENT_CONTROL_CODE_ENABLE_PROVIDER,5,1,0,250,&args);
        if (rc) return rc;
        DWORD processed=ERROR_INVALID_DATA;
        try {
            TRACEHANDLE reader=s.reader;
            std::thread consume([reader,&processed]() mutable {
                processed=ProcessTrace(&reader,1,nullptr,nullptr);
            });
            Sleep(180);
            rc=s.stop();
            if (rc) {
                CloseTrace(s.reader);
                s.reader=INVALID_PROCESSTRACE_HANDLE;
            }
            consume.join();
        } catch (...) { return ERROR_NOT_ENOUGH_MEMORY; }
        if (rc) return rc;
        if (processed) return processed;
        if (p.EventsLost || p.RealTimeBuffersLost || winner()<0) return ERROR_INVALID_DATA;
        return ERROR_SUCCESS;
    }
};
}

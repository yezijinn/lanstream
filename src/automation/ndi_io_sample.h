#pragma once
#include <evntrace.h>
#include <evntcons.h>
#include <array>
#include <cstring>
#include <thread>
#include <string>

namespace automation {
// A child can be terminated by the control panel during the short sample.
// Include process creation time to avoid collisions after PID reuse.
inline std::wstring childIoSession(HANDLE process,DWORD pid) {
    FILETIME created{},exitTime{},kernel{},user{};
    if(!GetProcessTimes(process,&created,&exitTime,&kernel,&user))return {};
    return L"LanStreamNdiChild-"+std::to_wstring(pid)+L"-"+
        std::to_wstring((ULONGLONG(created.dwHighDateTime)<<32)|created.dwLowDateTime);
}
inline void cleanupChildIo(HANDLE process,DWORD pid) noexcept {
    try {
        const auto name=childIoSession(process,pid);
        if(name.empty())return;
        struct { EVENT_TRACE_PROPERTIES props; wchar_t name[256]; } data{};
        data.props.Wnode.BufferSize=sizeof(data);
        data.props.LoggerNameOffset=sizeof(data.props);
        ControlTraceW(0,name.c_str(),&data.props,EVENT_TRACE_CONTROL_STOP);
    }catch(...){}
}
// A bounded, PID-filtered AFD sample. Never persist events or buffer contents.
// Multiple AFD locations can describe one send; use relative activity only.
class NdiIoSample {
    inline static constexpr GUID afd={0xe53c6823,0x7bb8,0x44bb,{0x90,0xdc,0x3f,0x86,0x09,0x0d,0x48,0xa6}};
    struct Candidate { DWORD id=0, count=0; };
    std::array<Candidate,64> threads{};
    DWORD owner, total=0;
    bool overflow=false;
    static void WINAPI record(PEVENT_RECORD r) noexcept {
        auto& self=*static_cast<NdiIoSample*>(r->UserContext);
        const auto& h=r->EventHeader;
        if(h.ProviderId!=afd || h.ProcessId!=self.owner || h.EventDescriptor.Id!=1003 ||
           (h.Flags & EVENT_HEADER_FLAG_32_BIT_HEADER) || r->UserDataLength<44)return;
        DWORD enter=0, length=0;
        std::memcpy(&enter,r->UserData,4);
        std::memcpy(&length,static_cast<const BYTE*>(r->UserData)+36,4);
        if(enter!=0 || length<1024 || !h.ThreadId)return;
        ++self.total;
        for(auto& t:self.threads) {
            if(!t.id || t.id==h.ThreadId){t.id=h.ThreadId;++t.count;return;}
        }
        self.overflow=true;
    }
public:
    explicit NdiIoSample(DWORD pid):owner(pid){}
    DWORD select(DWORD& tid,DWORD& percent) {
        struct Storage { EVENT_TRACE_PROPERTIES props; wchar_t name[256]; } data{};
        auto& p=data.props;
        p.Wnode.BufferSize=sizeof(data);
        p.Wnode.ClientContext=1;
        p.Wnode.Flags=WNODE_FLAG_TRACED_GUID;
        if(FAILED(CoCreateGuid(&p.Wnode.Guid)))return ERROR_INVALID_DATA;
        p.LoggerNameOffset=sizeof(p);
        p.LogFileMode=EVENT_TRACE_REAL_TIME_MODE;
        p.BufferSize=64;p.MinimumBuffers=8;p.MaximumBuffers=32;p.FlushTimer=1;
        auto name=owner==GetCurrentProcessId()?childIoSession(GetCurrentProcess(),owner):L"LanStreamNdiIo-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64());
        if(name.empty())return ERROR_INVALID_DATA;
        TRACEHANDLE session=0;
        auto err=StartTraceW(&session,name.c_str(),&p);
        if(err)return err;
        auto stop=[&](){return ControlTraceW(session,nullptr,&p,EVENT_TRACE_CONTROL_STOP);};
        EVENT_FILTER_DESCRIPTOR filter{};
        filter.Ptr=reinterpret_cast<ULONGLONG>(&owner);
        filter.Size=sizeof(owner);
        filter.Type=EVENT_FILTER_TYPE_PID;
        ENABLE_TRACE_PARAMETERS params{};
        params.Version=ENABLE_TRACE_PARAMETERS_VERSION_2;
        params.EnableFilterDesc=&filter;
        params.FilterDescCount=1;
        err=EnableTraceEx2(session,&afd,EVENT_CONTROL_CODE_ENABLE_PROVIDER,5,2,0,0,&params);
        if(err){stop();return err;}
        EVENT_TRACE_LOGFILEW file{};
        file.LoggerName=name.data();
        file.ProcessTraceMode=PROCESS_TRACE_MODE_EVENT_RECORD|PROCESS_TRACE_MODE_REAL_TIME|PROCESS_TRACE_MODE_RAW_TIMESTAMP;
        file.EventRecordCallback=record;file.Context=this;
        auto trace=OpenTraceW(&file);
        if(trace==INVALID_PROCESSTRACE_HANDLE){
            err=GetLastError();stop();return err?err:ERROR_INVALID_HANDLE;
        }
        ULONG result=0;
        std::thread consumer;
        try { consumer=std::thread([&]{result=ProcessTrace(&trace,1,nullptr,nullptr);}); }
        catch(...){stop();CloseTrace(trace);return ERROR_NOT_ENOUGH_MEMORY;}
        Sleep(650);
        err=stop();
        if(err)CloseTrace(trace);
        consumer.join();
        if(!err)CloseTrace(trace);
        if(err||result)return err?err:result;
        if(overflow||p.EventsLost||p.RealTimeBuffersLost)return ERROR_MORE_DATA;
        Candidate best{};
        for(auto t:threads)if(t.count>best.count)best=t;
        percent=total?static_cast<DWORD>(100ULL*best.count/total):0;
        if(best.count<32||percent<80)return ERROR_NOT_FOUND;
        tid=best.id;
        return ERROR_SUCCESS;
    }
};
}

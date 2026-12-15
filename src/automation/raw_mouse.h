#pragma once
#include "../gui/gui.h"
#include "drift_evidence.h"
#include <atomic>
#include <future>
#include <thread>
#include <mutex>
#include <filesystem>

namespace automation {
class RawMouse {
    struct Event { HANDLE device; LONG x,y; USHORT buttons; LONGLONG tick; };
    std::vector<Event> events;
    std::mutex mutex;
    std::ofstream file;
    std::thread worker;
    std::atomic<bool> quit{false};
    HANDLE selected=nullptr;
    POINT position{};
    bool waitForPress=false;
    static LRESULT CALLBACK receive(HWND w,UINT msg,WPARAM wp,LPARAM lp) {
        if(msg==WM_INPUT) {
            auto* self=reinterpret_cast<RawMouse*>(GetWindowLongPtrW(w,GWLP_USERDATA));
            RAWINPUT data{};
            UINT size=sizeof(data);
            if(self && GetRawInputData(reinterpret_cast<HRAWINPUT>(lp),RID_INPUT,&data,&size,
                sizeof(RAWINPUTHEADER))==sizeof(data) && data.header.dwType==RIM_TYPEMOUSE) {
                auto &m=data.data.mouse;
                auto dev=data.header.hDevice;
                LARGE_INTEGER tick; QueryPerformanceCounter(&tick);
                std::lock_guard<std::mutex> lock(self->mutex);
                self->file<<tick.QuadPart<<','<<dev<<','<<m.lLastX<<','<<m.lLastY<<','<<m.usButtonFlags<<'\n';
                if(dev && dev==self->selected){
                    // Keep all raw events, but positioning the pointer before a
                    // release test must not drag the scene out of the crop.
                    if(m.usButtonFlags & RI_MOUSE_LEFT_BUTTON_DOWN)self->waitForPress=false;
                    if(!self->waitForPress){ self->position.x+=m.lLastX;self->position.y+=m.lLastY; }
                }
                self->events.push_back({dev,m.lLastX,m.lLastY,m.usButtonFlags,tick.QuadPart});
            }
        }
        return DefWindowProcW(w,msg,wp,lp);
    }
public:
    void waitForLeftPress(){std::lock_guard<std::mutex> l(mutex);waitForPress=true;}
    struct Sum { DriftEvidence drift; int moves=0,x=0,y=0,down=0,up=0,otherButtons=0; LONGLONG firstMove=0,lastMove=0; };
    explicit RawMouse(const std::filesystem::path& path):file(path) {
        if(!file) throw std::runtime_error("HID log unavailable");
        file<<"qpc,device,dx,dy,buttons\n";
        std::promise<bool> ready;
        auto f=ready.get_future();
        worker=std::thread([this,&ready](){
            WNDCLASSW cls{};
            cls.hInstance=GetModuleHandleW(nullptr); cls.lpszClassName=L"EtherTrialRaw";
            cls.lpfnWndProc=receive;
            RegisterClassW(&cls);
            auto w=CreateWindowW(cls.lpszClassName,L"",0,0,0,0,0,HWND_MESSAGE,nullptr,cls.hInstance,nullptr);
            SetWindowLongPtrW(w,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(this));
            RAWINPUTDEVICE id{1,2,RIDEV_INPUTSINK,w};
            ready.set_value(w && RegisterRawInputDevices(&id,1,sizeof(id)));
            while(!quit) {
                MSG m{};
                while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)) DispatchMessageW(&m);
                MsgWaitForMultipleObjects(0,nullptr,FALSE,20,QS_ALLINPUT);
            }
            id.dwFlags=RIDEV_REMOVE; id.hwndTarget=nullptr;
            RegisterRawInputDevices(&id,1,sizeof(id));
            DestroyWindow(w);
        });
        if(!f.get()){quit=true;worker.join();throw std::runtime_error("Raw Input registration failed");}
    }
    ~RawMouse(){quit=true;worker.join();}
    POINT camera(){std::lock_guard<std::mutex> l(mutex); return position;}
    template<class Visitor> void visit(Visitor emit){
        std::lock_guard<std::mutex> l(mutex);
        for(size_t i=0;i<events.size();++i){
            const auto& e=events[i];
            if(selected && e.device==selected)emit(i+1,e.tick,e.x,e.y,e.buttons);
        }
    }
    size_t mark(){std::lock_guard<std::mutex> l(mutex);return events.size();}
    Sum sum(size_t start,bool identify=false,LONGLONG after=0,size_t end=SIZE_MAX) {
        std::lock_guard<std::mutex> l(mutex);
        Sum s;
        for(size_t i=start;i<events.size() && i<end;++i) {
            const auto& e=events[i];
            if(e.tick<=after)continue;
            if(identify && e.device && (e.x||e.y)) {
                if(selected && selected!=e.device) throw std::runtime_error("Multiple HID sources");
                selected=e.device;
            }
            if(!selected || e.device!=selected) continue;
            if(e.x||e.y){
                if(!s.moves)s.firstMove=e.tick;
                ++s.moves;s.lastMove=e.tick;
            }
            s.x+=e.x; s.y+=e.y;
            s.drift.add(e.x);
            if(e.buttons&RI_MOUSE_LEFT_BUTTON_DOWN) ++s.down;
            if(e.buttons&RI_MOUSE_LEFT_BUTTON_UP) ++s.up;
            if(e.buttons & ~(RI_MOUSE_LEFT_BUTTON_DOWN | RI_MOUSE_LEFT_BUTTON_UP)) ++s.otherButtons;
        }
        return s;
    }
    // Ignore incidental desktop clicks before the requested hold, never discard
    // a movement following a qualifying release. QPC is shared with the CSV.
    size_t heldFrom(size_t start,LONGLONG minimumTicks) {
        std::lock_guard<std::mutex> l(mutex);
        size_t down=SIZE_MAX;
        for(size_t i=start;i<events.size();++i) {
            const auto& e=events[i];
            if(e.device!=selected) continue;
            if(e.buttons&RI_MOUSE_LEFT_BUTTON_DOWN) down=i;
            if(e.buttons&RI_MOUSE_LEFT_BUTTON_UP){
                if(down!=SIZE_MAX && e.tick-events[down].tick>=minimumTicks) return down;
                down=SIZE_MAX;
            }
        }
        return SIZE_MAX;
    }
    size_t afterRelease(size_t start){
        std::lock_guard<std::mutex> l(mutex);
        for(size_t i=start;i<events.size();++i)
            if(events[i].device==selected && (events[i].buttons&RI_MOUSE_LEFT_BUTTON_UP)) return i+1;
        throw std::runtime_error("No physical release");
    }
    std::string device(){
        wchar_t name[512]{}; UINT n=512;
        GetRawInputDeviceInfoW(selected,RIDI_DEVICENAME,name,&n);
        return wideToUtf8(name).substr(0,30);
    }
};
}

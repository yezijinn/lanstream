#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstdint>
#include <vector>
#include <algorithm>
// Manual acceptance sink. No input emulation. Only receive mouse events on our own blank surface.
struct Row { long long time; UINT_PTR device; LONG x,y; int flags; };
static std::vector<Row> rows;
static bool armed=false, stop=false;
static LRESULT CALLBACK proc(HWND w,UINT m,WPARAM a,LPARAM b){
    LARGE_INTEGER now{};QueryPerformanceCounter(&now);
    if(m==WM_INPUT && armed){
        RAWINPUT raw{};UINT n=sizeof(raw);
        if(GetRawInputData(reinterpret_cast<HRAWINPUT>(b),RID_INPUT,&raw,&n,sizeof(RAWINPUTHEADER))==sizeof(raw)
            && raw.header.dwType==RIM_TYPEMOUSE){
            const auto& r=raw.data.mouse;
            rows.push_back({now.QuadPart,reinterpret_cast<UINT_PTR>(raw.header.hDevice),r.lLastX,r.lLastY,r.usButtonFlags});
        }
    }
    if(m==WM_LBUTTONDOWN || m==WM_LBUTTONUP){
        rows.push_back({now.QuadPart,0,0,0,m==WM_LBUTTONDOWN?-1:-2});
        return 0;
    }
    if(m==WM_PAINT){
        PAINTSTRUCT p{};auto dc=BeginPaint(w,&p);
        RECT r{};GetClientRect(w,&r);
        SetTextColor(dc,RGB(255,255,255));SetBkMode(dc,TRANSPARENT);
        DrawTextW(dc,L"KMBoxNet HID test   |   F1 stop",-1,&r,DT_CENTER|DT_VCENTER|DT_SINGLELINE);
        EndPaint(w,&p);return 0;
    }
    if(m==WM_CLOSE || (armed && m==WM_KILLFOCUS)){stop=true;return 0;}
    return DefWindowProcW(w,m,a,b);
}
int main(){
    SetProcessDPIAware();rows.reserve(4096);
    WNDCLASSW c{};c.lpfnWndProc=proc;c.hInstance=GetModuleHandleW(nullptr);
    c.lpszClassName=L"LanStreamHidSink145";c.hbrBackground=static_cast<HBRUSH>(GetStockObject(DKGRAY_BRUSH));
    c.hCursor=LoadCursorW(nullptr,MAKEINTRESOURCEW(32512));
    if(!RegisterClassW(&c))return 1;
    int x=GetSystemMetrics(SM_CXSCREEN)/2,y=GetSystemMetrics(SM_CYSCREEN)/2;
    HWND w=CreateWindowExW(WS_EX_TOPMOST,c.lpszClassName,L"HID acceptance",WS_POPUP,x-400,y-300,800,600,nullptr,nullptr,c.hInstance,nullptr);
    RAWINPUTDEVICE mouse{1,2,0,w};
    if(!w || !RegisterRawInputDevices(&mouse,1,sizeof(mouse)))return 2;
    ShowWindow(w,SW_SHOW);SetForegroundWindow(w);
    LARGE_INTEGER f{};QueryPerformanceFrequency(&f);
    auto start=GetTickCount64();
    while(!stop && GetTickCount64()-start<25000){
        MSG m{};while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE))DispatchMessageW(&m);
        if(GetAsyncKeyState(VK_F1)&0x8000)break;
        if(!armed && GetForegroundWindow()==w){
            if(GetAsyncKeyState(VK_LBUTTON)&0x8000)break;
            SetCursorPos(x,y);armed=true;
            printf("%llu %lld\n",static_cast<unsigned long long>(reinterpret_cast<UINT_PTR>(w)),f.QuadPart);fflush(stdout);
        }
        if(!armed && GetTickCount64()-start>2000)break;
        MsgWaitForMultipleObjects(0,nullptr,FALSE,5,QS_ALLINPUT);
    }
    DestroyWindow(w);
    for(auto& r:rows)printf("%lld,%llu,%ld,%ld,%d\n",r.time,static_cast<unsigned long long>(r.device),r.x,r.y,r.flags);
    return armed?0:3;
}

// Offline diagnostic for the 320 px ndi_present test window only.
// cl /nologo /W4 /WX /O2 /MT /EHsc /std:c++17 client_surface_test.cpp user32.lib gdi32.lib
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cwchar>
#include <vector>
namespace {
constexpr int side=320;
struct Row { long long start, ready, end; unsigned hash; int ok; };
static long long freq=0;
long long now(){
    LARGE_INTEGER t{};
    QueryPerformanceCounter(&t);
    return (t.QuadPart/freq)*1000000 + (t.QuadPart%freq)*1000000/freq;
}
struct Surface {
    HDC target=CreateCompatibleDC(nullptr);
    HBITMAP dib=nullptr;
    HGDIOBJ previous=nullptr;
    void* pixels=nullptr;
    HANDLE timer=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS);
    ~Surface(){
        if(previous && previous!=HGDI_ERROR) SelectObject(target,previous);
        if(dib) DeleteObject(dib);
        if(target) DeleteDC(target);
        if(timer) CloseHandle(timer);
    }
    bool init(){
        BITMAPINFO info{};
        auto &h=info.bmiHeader;
        h.biSize=sizeof(h); h.biWidth=side; h.biHeight=-side;
        h.biPlanes=1; h.biBitCount=32; h.biCompression=BI_RGB;
        if(!target||!timer) return false;
        dib=CreateDIBSection(target,&info,DIB_RGB_COLORS,&pixels,nullptr,0);
        if(!dib||!pixels)return false;
        previous=SelectObject(target,dib);
        return previous && previous!=HGDI_ERROR;
    }
    unsigned hash() const{
        const auto p=static_cast<const std::uint32_t*>(pixels);
        unsigned v=2166136261u;
        for(unsigned y=0;y<side;y+=2)
            for(unsigned x=0;x<side;x+=2)v=(v^(p[y*side+x]&0xffffffu))*16777619u;
        return v;
    }
};
}
int wmain(int argc,wchar_t** argv){
    if(argc!=4)return 1;
    const bool print=wcscmp(argv[2],L"print")==0;
    if(!print && wcscmp(argv[2],L"blit"))return 1;
    DWORD pid=wcstoul(argv[1],nullptr,10);
    if(!pid)return 1;
    SetProcessDPIAware();
    HWND w=FindWindowW(L"LanStreamNdiPresent",L"NDI - F1");
    auto valid=[&]{
        RECT rect{}; DWORD owner=0;
        return w && GetWindowThreadProcessId(w,&owner) && owner==pid &&
               IsWindowVisible(w) && !IsIconic(w) && GetClientRect(w,&rect) &&
               rect.right==side && rect.bottom==side;
    };
    LARGE_INTEGER f{};
    if(!valid() || !QueryPerformanceFrequency(&f))return 2;
    freq=f.QuadPart;
    Surface target;
    if(!target.init())return 3;
    std::vector<Row> trace(4096);
    size_t n=0;
    const auto stop=now()+5200000;
    auto due=now();
    while(n<trace.size() && now()<stop){
        if(!valid() || GetAsyncKeyState(VK_F1)&0x8000)return 4;
        // Alternate sentinels so a successful call without any content is visible.
        static_cast<unsigned*>(target.pixels)[0]=0xff000000u+static_cast<unsigned>(n%2);
        const auto start=now();
        BOOL ok=FALSE;
        if(print){
            ok=PrintWindow(w,target.target,PW_CLIENTONLY|PW_RENDERFULLCONTENT);
        }else if(HDC src=GetDC(w)){
            ok=BitBlt(target.target,0,0,side,side,src,0,0,SRCCOPY);
            ReleaseDC(w,src);
        }
        const BOOL flushed=GdiFlush();
        const auto ready=now();
        const auto hash=target.hash();
        trace[n++]={start,ready,now(),hash,int(ok && flushed)};
        due+=2083;
        auto delta=due-now();
        if(delta<=0){due=now()+500;delta=500;}
        LARGE_INTEGER timeout{};
        timeout.QuadPart=-10*delta;
        if(!SetWaitableTimer(target.timer,&timeout,0,nullptr,nullptr,FALSE) ||
           WaitForSingleObject(target.timer,100)!=WAIT_OBJECT_0)return 5;
    }
    FILE* file=nullptr;
    if(_wfopen_s(&file,argv[3],L"wbx"))return 6;
    if(!file)return 6;
    std::fprintf(file,"begin,ready,end,hash,ok\n");
    for(size_t i=0;i<n;++i){
        auto &v=trace[i];
        std::fprintf(file,"%lld,%lld,%lld,%u,%d\n",v.start,v.ready,v.end,v.hash,v.ok);
    }
    return fclose(file)==0 && n ? 0 : 7;
}
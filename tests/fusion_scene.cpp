// Run from an empty evidence directory. See tests/README.md.
// Read-only Raw Input. No SendInput, no clicks, no application output commands.
#include "../src/automation/raw_mouse.h"
#include "../src/automation/target_scene.h"
#include <cmath>
#include <iostream>
#include <mmsystem.h>
#include <dwmapi.h>
#include <cstring>

std::string wideToUtf8(const std::wstring& s) {
    int n = WideCharToMultiByte(CP_UTF8,0,s.c_str(),-1,nullptr,0,nullptr,nullptr);
    std::string out(n,'\0');
    WideCharToMultiByte(CP_UTF8,0,s.c_str(),-1,out.data(),n,nullptr,nullptr);
    return out;
}
static long long clockTicks() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

int wmain(int argc, wchar_t** argv) try {
    const bool extended=argc==5 && std::wstring(argv[4])==L"--compare";
    if((argc!=2 && argc!=4 && !extended) || std::filesystem::exists("hid.csv")) return 2;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const auto image=automation::benchmarkCrop(argv[1],640);
    const bool independent = argc>=4;
    std::vector<unsigned char> stand, low;
    if (independent) {
        stand=automation::benchmarkCrop(argv[2],640);
        low=automation::benchmarkCrop(argv[3],640);
    }
    constexpr int side=360;
    int left=(GetSystemMetrics(SM_CXSCREEN)-side)/2;
    int top=(GetSystemMetrics(SM_CYSCREEN)-side)/2;
    WNDCLASSW cls{};
    cls.lpszClassName=L"FusionValidation";
    cls.hInstance=GetModuleHandleW(nullptr);
    cls.lpfnWndProc=DefWindowProcW;
    if(!RegisterClassW(&cls))return 8;
    HWND win=CreateWindowExW(WS_EX_TOPMOST|WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE,cls.lpszClassName,L"Fusion trial",
        WS_POPUP|WS_VISIBLE,left,top,side,side,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    if(!win) return 3;
    HDC dc=GetDC(win),mem=CreateCompatibleDC(dc);
    HBITMAP bmp=CreateCompatibleBitmap(dc,side,side);
    HGDIOBJ old=SelectObject(mem,bmp);
    BITMAPINFO desc{};
    desc.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
    desc.bmiHeader.biWidth=640; desc.bmiHeader.biHeight=-640;
    desc.bmiHeader.biPlanes=1; desc.bmiHeader.biBitCount=32;
    auto cover=CreateSolidBrush(RGB(55,59,65));
    automation::RawMouse mouse(L"hid.csv");
    auto crop = [&](int x,int y,int width,int height) {
        std::vector<unsigned char> pixels(size_t(width)*height*4);
        for(int row=0;row<height;++row)
            std::memcpy(pixels.data()+size_t(row)*width*4,
                        image.data()+size_t((y+row)*640+x)*4,size_t(width)*4);
        return pixels;
    };
    const auto personA=crop(225,207,71,231),personB=crop(296,244,86,203);
    auto draw = [&](const std::vector<unsigned char>& pixels,int x,int y,int w,int h) {
        auto header=desc;
        header.bmiHeader.biWidth=w;header.bmiHeader.biHeight=-h;
        StretchDIBits(mem,x,y,w,h,0,0,w,h,pixels.data(),&header,DIB_RGB_COLORS,SRCCOPY);
    };
    auto start=GetTickCount64();
    POINT saved{};
    GetCursorPos(&saved);
    struct CursorGuard {
        POINT before;
        ~CursorGuard(){ ClipCursor(nullptr);SetCursorPos(before.x,before.y); }
    } guard{saved};
    SetCursorPos(left+side/2,top+side/2);
    RECT clip{left+4,top+4,left+side-4,top+side-4};
    if(!ClipCursor(&clip))return 7;
    ULONGLONG zero=0;
    bool identified=false;
    std::ofstream csv("scene.csv");
    LARGE_INTEGER hz;QueryPerformanceFrequency(&hz);
    csv<<"qpc,hz,ms,phase,panX,panY,rightX,rightY,leftX,leftY\n";
    POINT origin{};
    int status=4;
    while(GetTickCount64()-start<45000) {
        MSG m{};
        while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)){TranslateMessage(&m);DispatchMessageW(&m);}
        if(!IsWindowVisible(win)||GetAsyncKeyState(VK_ESCAPE)&0x8000||std::filesystem::exists("stop"))break;
        if(!identified && std::filesystem::exists("identify")) {
            auto s=mouse.sum(0,true);
            if(!s.moves || s.down || s.up || s.otherButtons)break;
            std::ofstream("device.txt")<<mouse.device();
            identified=true;
        }
        if(identified && !zero && std::filesystem::exists("go")) {
            origin=mouse.camera();
            zero=GetTickCount64();
        }
        if(WindowFromPoint({left+side/2,top+side/2})!=win)break;
        int ms=zero?int(GetTickCount64()-zero):-1;
        if(ms>=(extended?12200:7800) && status!=0){std::ofstream("done")<<ms;status=0;}
        if(identified) {
            auto s=mouse.sum(0);
            if(s.down || s.up || s.otherButtons){status=5;break;}
        }
        POINT pt=mouse.camera();
        int x=zero?int(std::lround(.35*(pt.x-origin.x))):0;
        int y=zero?int(std::lround(.35*(pt.y-origin.y))):0;
        if(abs(x)>105||abs(y)>110){status=6;break;}
        // klbq val/00177, two characters in the original scene. All coordinates
        // are source pixels. The simulated camera changes the crop, never scale.
        int phase=ms<0?-1:ms<1300?0:ms<2400?1:ms<3700?2:ms<4800?3:ms<5900?4:ms<6800?5:6;
        int drift=ms<1300?0:int(std::lround(18.*sin((ms-1300)*.003)));
        int dx=side/2-333-x+drift,dy=side/2-345-y;
        POINT bPos{160+drift-x,160-y},aPos{93+drift-x,138-y};
        if (!independent) {
            draw(image,dx,dy,640,640);
            if(phase==2 || phase==3 || phase==5) {
                RECT r={dx+296,dy+(phase==2?318:phase==3?289:235),dx+391,dy+455};
                FillRect(mem,&r,cover);
            }
        } else if (ms < 5100) {
            // Two independent source-pixel paths. A passes in front, then behind.
            phase=ms<0?-1:ms<1100?0:ms<3100?1:2;
            int t=(std::max)(0,ms-1100);
            int progress=2000-abs(2000-t);
            aPos={70+int(std::lround(progress*.088))-x,138+int(std::lround(9*sin(t*.004)))-y};
            bPos={160+int(std::lround(16*sin(t*.003)))-x,160-y};
            RECT canvas{0,0,side,side};FillRect(mem,&canvas,cover);
            auto drawA=[&](){draw(personA,20+aPos.x-40,20+aPos.y-116,71,231);};
            auto drawB=[&](){draw(personB,20+bPos.x-37,20+bPos.y-101,86,203);};
            if (phase==1) {drawB();drawA();} else {drawA();drawB();}
        } else if(extended && ms>=7800) {
            // B stays visible above a partial cover. A is present but remains off-centre.
            // Restore the same image before slow horizontal movement.
            phase=ms<8600?6:ms<9800?7:ms<10400?8:9;
            const int slow=phase==9?int(std::lround(16.0*sin((ms-10400)*.0029))):0;
            dx=side/2-333-x+slow;
            draw(image,dx,dy,640,640);
            bPos={160+slow-x,160-y};aPos={93+slow-x,138-y};
            if(phase==7){
                RECT r={dx+296,dy+289,dx+391,dy+455};
                FillRect(mem,&r,cover);
            }
        } else {
            // Actual separate poses, not consecutive frames from a video.
            phase=ms<6000?3:ms<6900?4:5;
            int poseShift=phase==4?int(std::lround(5*sin((ms-6000)*.013))):0;
            bPos={160+poseShift-x,160-y+(phase==4?36:0)};
            aPos={-1,-1};
            draw(phase==4?low:stand,side/2-270+poseShift-x,side/2-323-y,640,640);
        }
        SetPixelV(mem,0,0,RGB(ms&255,0,0));
        BitBlt(dc,0,0,side,side,mem,0,0,SRCCOPY);
        GdiFlush();
        csv<<clockTicks()<<','<<hz.QuadPart<<','<<ms<<','<<phase<<','<<x<<','<<y<<','
           <<bPos.x<<','<<bPos.y<<','<<aPos.x<<','<<aPos.y<<'\n';
        if(!std::filesystem::exists("ready"))std::ofstream("ready")<<1;
        if(FAILED(DwmFlush()))Sleep(5);
    }
    SelectObject(mem,old);DeleteObject(cover);DeleteObject(bmp);DeleteDC(mem);ReleaseDC(win,dc);DestroyWindow(win);
    return status;
} catch(const std::exception& e){ std::cerr<<e.what()<<'\n';return 1; }


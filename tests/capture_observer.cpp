// Compare the FIRST observable desktop/window pixels with the normal WGC receiver.
// Only for tests/ndi_present.cpp. No sender, images, hooks or access to the source process.
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_5.h>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <vector>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#pragma comment(lib,"windowsapp.lib")
#pragma comment(lib,"d3d11.lib")
#pragma comment(lib,"user32.lib")
using winrt::check_hresult;
using winrt::com_ptr;
namespace cap=winrt::Windows::Graphics::Capture;
namespace gfx=winrt::Windows::Graphics::DirectX;
constexpr unsigned side=320;
static long long freq;
static long long us() {
    LARGE_INTEGER t{};
    QueryPerformanceCounter(&t);
    return t.QuadPart/freq*1000000+t.QuadPart%freq*1000000/freq;
}
struct Row {
    long long begin, received, ready, end, lastEmpty;
    unsigned hash, updates, empty, inner;
};
static unsigned fingerprint(const D3D11_MAPPED_SUBRESOURCE& data, unsigned inset) {
    unsigned hash=2166136261u;
    for (unsigned y=inset;y<side-inset;y+=2) {
        auto row=reinterpret_cast<const unsigned*>(static_cast<const uint8_t*>(data.pData)+y*data.RowPitch);
        for(unsigned x=inset;x<side-inset;x+=2) hash=(hash^(row[x]&0xffffffu))*16777619u;
    }
    return hash;
}
static int measure(HWND hwnd, DWORD pid, bool desktop, const wchar_t* dest) {
    const auto valid=[&] {
        DWORD owner=0;
        RECT r{};
        return GetWindowThreadProcessId(hwnd,&owner) && owner==pid && IsWindowVisible(hwnd)
            && !IsIconic(hwnd) && GetWindowRect(hwnd,&r) && r.right-r.left==side && r.bottom-r.top==side;
    };
    if(!valid()) return 3;
    com_ptr<ID3D11Device> device;
    com_ptr<ID3D11DeviceContext> ctx;
    check_hresult(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        nullptr,0,D3D11_SDK_VERSION,device.put(),nullptr,ctx.put()));
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width=desc.Height=side; desc.ArraySize=desc.MipLevels=desc.SampleDesc.Count=1;
    desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.Usage=D3D11_USAGE_STAGING;
    desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    com_ptr<ID3D11Texture2D> staging;
    check_hresult(device->CreateTexture2D(&desc,nullptr,staging.put()));
    auto dx=device.as<IDXGIDevice>();
    cap::Direct3D11CaptureFramePool pool{nullptr};
    cap::GraphicsCaptureSession session{nullptr};
    com_ptr<IDXGIOutputDuplication> dup;
    winrt::handle alarm;
    D3D11_BOX crop{0,0,0,side,side,1};
    RECT origin{};
    if(desktop) {
        com_ptr<IDXGIAdapter> ad;
        check_hresult(dx->GetAdapter(ad.put()));
        com_ptr<IDXGIOutput> out;
        check_hresult(ad->EnumOutputs(0,out.put()));
        DXGI_OUTPUT_DESC od{};
        check_hresult(out->GetDesc(&od));
        if (!GetWindowRect(hwnd,&origin) || od.Rotation!=DXGI_MODE_ROTATION_IDENTITY ||
            origin.left<od.DesktopCoordinates.left || origin.top<od.DesktopCoordinates.top ||
            origin.right>od.DesktopCoordinates.right || origin.bottom>od.DesktopCoordinates.bottom) return 4;
        crop.left=origin.left-od.DesktopCoordinates.left; crop.right=crop.left+side;
        crop.top=origin.top-od.DesktopCoordinates.top; crop.bottom=crop.top+side;
        check_hresult(out.as<IDXGIOutput5>()->DuplicateOutput1(device.get(),0,1,&desc.Format,dup.put()));
    } else {
        auto factory=winrt::get_activation_factory<cap::GraphicsCaptureItem,IGraphicsCaptureItemInterop>();
        cap::GraphicsCaptureItem item{nullptr};
        check_hresult(factory->CreateForWindow(hwnd,winrt::guid_of<cap::GraphicsCaptureItem>(),winrt::put_abi(item)));
        if (item.Size().Width!=side || item.Size().Height!=side) return 5;
        com_ptr<::IInspectable> inspect;
        check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dx.get(),inspect.put()));
        auto d=inspect.as<gfx::Direct3D11::IDirect3DDevice>();
        pool=cap::Direct3D11CaptureFramePool::CreateFreeThreaded(d,gfx::DirectXPixelFormat::B8G8R8A8UIntNormalized,2,item.Size());
        session=pool.CreateCaptureSession(item);
        session.IsCursorCaptureEnabled(false);
        if(session.IsCursorCaptureEnabled()) return 6;
        alarm.attach(CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS));
        if(!alarm) return 7;
        session.StartCapture();
    }
    std::vector<Row> rows(20000);
    size_t n=0;
    const auto deadline=us()+60000000;
    long long lastEmpty=0;
    unsigned empty=0;
    while(n<rows.size() && us()<deadline && !(GetAsyncKeyState(VK_F1)&0x8000) &&
          GetFileAttributesW(L"observer.stop")==INVALID_FILE_ATTRIBUTES && valid()) {
        com_ptr<ID3D11Texture2D> src;
        cap::Direct3D11CaptureFrame frame{nullptr};
        long long acquired=0;
        unsigned updates=1;
        const auto start=us();
        if(desktop) {
            DXGI_OUTDUPL_FRAME_INFO fi{};
            com_ptr<IDXGIResource> tex;
            const HRESULT hr=dup->AcquireNextFrame(16,&fi,tex.put());
            acquired=us();
            if (hr==DXGI_ERROR_WAIT_TIMEOUT) continue;
            check_hresult(hr);
            if (!fi.LastPresentTime.QuadPart) {check_hresult(dup->ReleaseFrame());continue;}
            RECT r{};
            if(!valid() || !GetWindowRect(hwnd,&r) || !EqualRect(&r,&origin) ||
               WindowFromPoint({r.left+160,r.top+160})!=hwnd) {dup->ReleaseFrame();break;}
            src=tex.as<ID3D11Texture2D>();
            updates=fi.AccumulatedFrames;
        } else {
            frame=pool.TryGetNextFrame();
            acquired=us();
            if (!frame) {
                lastEmpty=acquired;
                ++empty;
                LARGE_INTEGER due{};due.QuadPart=-4000;
                if(!SetWaitableTimer(alarm.get(),&due,0,nullptr,nullptr,FALSE) ||
                   WaitForSingleObject(alarm.get(),100)!=WAIT_OBJECT_0) return 8;
                continue;
            }
            if (frame.ContentSize().Width!=side || frame.ContentSize().Height!=side) break;
            auto access=frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
            check_hresult(access->GetInterface(IID_PPV_ARGS(src.put())));
        }
        ctx->CopySubresourceRegion(staging.get(),0,0,0,0,src.get(),0,&crop);
        D3D11_MAPPED_SUBRESOURCE m{};
        check_hresult(ctx->Map(staging.get(),0,D3D11_MAP_READ,0,&m));
        const auto ready=us();
        unsigned hash=fingerprint(m,0);
        // The system capture border can cover edge pixels only on the desktop.
        unsigned inner=fingerprint(m,8);
        ctx->Unmap(staging.get(),0);
        src=nullptr;
        if (desktop) check_hresult(dup->ReleaseFrame());
        else frame.Close();
        rows[n++]={start,acquired,ready,us(),lastEmpty,hash,updates,empty,inner};
        empty=0;lastEmpty=0;
    }
    if(session) session.Close();
    if(pool) pool.Close();
    FILE* out=nullptr; _wfopen_s(&out,dest,L"wbx");
    if(!out) return 9;
    std::fprintf(out,"begin,acquired,ready,end,lastEmpty,hash,updates,empty,inner\n");
    for(size_t i=0;i<n;i++) {
        auto& r=rows[i];
        std::fprintf(out,"%lld,%lld,%lld,%lld,%lld,%u,%u,%u,%u\n",r.begin,r.received,r.ready,r.end,r.lastEmpty,r.hash,r.updates,r.empty,r.inner);
    }
    return std::fclose(out)==0 && n>0 ? 0 : 10;
}
int wmain(int argc,wchar_t** argv) {
    if(argc==3 && !wcscmp(argv[1],L"reference")) {
        FILE* f=nullptr;
        if (_wfopen_s(&f,argv[2],L"rb")) return 11;
        std::vector<unsigned> pixels(side*side);
        D3D11_MAPPED_SUBRESOURCE data{pixels.data(),4*side,4*side*side};
        std::printf("hash,inner\n");
        while(fread(pixels.data(),4,pixels.size(),f)==pixels.size())
            std::printf("%u,%u\n",fingerprint(data,0),fingerprint(data,8));
        return fclose(f);
    }
    if(argc!=4 || (wcscmp(argv[2],L"desktop") && wcscmp(argv[2],L"pull")))return 1;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    LARGE_INTEGER f{};QueryPerformanceFrequency(&f);freq=f.QuadPart;
    winrt::init_apartment();
    try {
        auto hwnd=FindWindowW(L"LanStreamNdiPresent",L"NDI - F1");
        return measure(hwnd,wcstoul(argv[1],nullptr,10),!wcscmp(argv[2],L"desktop"),argv[3]);
    } catch (winrt::hresult_error const& e) {
        std::fprintf(stderr,"observer HR=%08X\n",unsigned(e.code().value));
        return 2;
    }
}

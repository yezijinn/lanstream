// Compare capture notifications on the monitor containing the test presenter.
// Records only timestamps and counts. No texture mapping, input or image retention.
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <cstdio>
#include <memory>
#include <vector>

using namespace winrt;
using namespace winrt::Windows::Graphics;
using namespace winrt::Windows::Graphics::Capture;
struct Sample { long long arrived, source; unsigned updates, pointer; };
static long long nowUs()
{
    static const auto freq=[] { LARGE_INTEGER f{}; QueryPerformanceFrequency(&f); return f.QuadPart; }();
    LARGE_INTEGER t{};
    QueryPerformanceCounter(&t);
    return (t.QuadPart/freq)*1000000+(t.QuadPart%freq)*1000000/freq;
}

int wmain(int argc, wchar_t** argv) try
{
    if(argc!=3) return 1;
    const bool wgc=!wcscmp(argv[1],L"wgc");
    if(!wgc && wcscmp(argv[1],L"dxgi")) return 1;
    init_apartment();
    HWND presenter=FindWindowW(L"LanStreamNdiPresent",L"NDI - F1");
    if(!presenter || !IsWindowVisible(presenter)) return 2;
    HMONITOR screen=MonitorFromWindow(presenter,MONITOR_DEFAULTTONULL);
    com_ptr<IDXGIFactory1> factory;
    check_hresult(CreateDXGIFactory1(IID_PPV_ARGS(factory.put())));
    com_ptr<IDXGIAdapter1> adapter;
    com_ptr<IDXGIOutput1> output;
    for(UINT i=0; !output; ++i)
    {
        check_hresult(factory->EnumAdapters1(i,adapter.put()));
        for(UINT j=0;;++j)
        {
            com_ptr<IDXGIOutput> candidate;
            auto hr=adapter->EnumOutputs(j,candidate.put());
            if(hr==DXGI_ERROR_NOT_FOUND) break;
            check_hresult(hr);
            DXGI_OUTPUT_DESC desc{};
            check_hresult(candidate->GetDesc(&desc));
            if(desc.Monitor==screen){output=candidate.as<IDXGIOutput1>();break;}
        }
        if(!output) adapter=nullptr;
    }
    com_ptr<ID3D11Device> device;
    check_hresult(D3D11CreateDevice(adapter.get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT,nullptr,0,D3D11_SDK_VERSION,device.put(),nullptr,nullptr));
    std::vector<Sample> samples;
    samples.reserve(4096);
    com_ptr<IDXGIOutputDuplication> dup;
    Direct3D11CaptureFramePool pool{nullptr};
    GraphicsCaptureSession session{nullptr};
    auto event=std::make_shared<handle>(CreateEventW(nullptr,FALSE,FALSE,nullptr));
    if(!*event) throw_last_error();
    event_token token{};
    if(wgc)
    {
        auto api=get_activation_factory<GraphicsCaptureItem,IGraphicsCaptureItemInterop>();
        GraphicsCaptureItem item{nullptr};
        check_hresult(api->CreateForMonitor(screen,guid_of<GraphicsCaptureItem>(),put_abi(item)));
        com_ptr<::IInspectable> native;
        check_hresult(CreateDirect3D11DeviceFromDXGIDevice(device.as<IDXGIDevice>().get(),native.put()));
        pool=Direct3D11CaptureFramePool::CreateFreeThreaded(
            native.as<winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice>(),winrt::Windows::Graphics::DirectX::DirectXPixelFormat::B8G8R8A8UIntNormalized,2,item.Size());
        session=pool.CreateCaptureSession(item);
        session.IsCursorCaptureEnabled(false);
        if(session.IsCursorCaptureEnabled()) return 3;
        if(auto v=session.try_as<IGraphicsCaptureSession5>())
        {
            v.MinUpdateInterval(winrt::Windows::Foundation::TimeSpan{0});
            std::fprintf(stderr,"interval=%lld\n",static_cast<long long>(v.MinUpdateInterval().count()));
        }
        token=pool.FrameArrived([event](auto const&, auto const&) noexcept {SetEvent(event->get());});
        session.StartCapture();
    }
    else check_hresult(output->DuplicateOutput(device.get(),dup.put()));
    LARGE_INTEGER f{};
    QueryPerformanceFrequency(&f);
    const auto start=nowUs();
    while(nowUs()-start<6500000)
    {
        if(!IsWindowVisible(presenter) || (GetAsyncKeyState(VK_F1)&0x8000)) return 4;
        if(wgc)
        {
            auto status=WaitForSingleObject(event->get(),50);
            if(status==WAIT_TIMEOUT) continue;
            if(status!=WAIT_OBJECT_0) throw_last_error();
            while(auto frame=pool.TryGetNextFrame())
            {
                samples.push_back({nowUs(),frame.SystemRelativeTime().count()/10,1,0});
                frame.Close();
            }
        }
        else
        {
            DXGI_OUTDUPL_FRAME_INFO info{};
            com_ptr<IDXGIResource> surface;
            auto hr=dup->AcquireNextFrame(50,&info,surface.put());
            if(hr==DXGI_ERROR_WAIT_TIMEOUT) continue;
            check_hresult(hr);
            auto stamp=info.LastPresentTime.QuadPart;
            samples.push_back({nowUs(),(stamp/f.QuadPart)*1000000+(stamp%f.QuadPart)*1000000/f.QuadPart,
                               info.AccumulatedFrames, unsigned(info.LastMouseUpdateTime.QuadPart!=0)});
            check_hresult(dup->ReleaseFrame());
        }
    }
    if(session){pool.FrameArrived(token);session.Close();pool.Close();}
    FILE* out=nullptr;
    if(_wfopen_s(&out,argv[2],L"wbx")!=0 || !out) return 5;
    std::fprintf(out,"arrived,source,updates,pointer\n");
    for(const auto& s:samples) std::fprintf(out,"%lld,%lld,%u,%u\n",s.arrived,s.source,s.updates,s.pointer);
    return std::fclose(out)==0 && !samples.empty()?0:6;
}
catch(const hresult_error& ex)
{
    std::fwprintf(stderr,L"capture failed %08x %ls\n",unsigned(ex.code().value),ex.message().c_str());
    return 7;
}

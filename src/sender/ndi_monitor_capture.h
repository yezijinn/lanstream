#pragma once
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <memory>
#include <utility>
#include <atomic>
#include "wgc_crop.h"
#pragma comment(lib, "windowsapp.lib")

namespace ether_stream {
namespace capture = winrt::Windows::Graphics::Capture;
namespace graphics = winrt::Windows::Graphics::DirectX;

// Optional cursor-free monitor capture for NDI and DXJP. Own all resources on the capture thread.
// A late FrameArrived callback can only signal its own retained event.
class NdiMonitorCapture {
    struct Apartment {
        Apartment() { winrt::init_apartment(); }
        ~Apartment() { winrt::uninit_apartment(); }
    } apartment_;
    static int64_t counter() noexcept {
        LARGE_INTEGER q{};
        QueryPerformanceCounter(&q);
        return q.QuadPart;
    }
    struct Notification {
        winrt::handle signal{CreateEventW(nullptr,FALSE,FALSE,nullptr)};
        std::atomic<int64_t> tick{0};
        std::atomic<DWORD> thread{0};
        std::atomic<uint64_t> count{0};
    };
    std::shared_ptr<Notification> event_;
    bool timing_=false;
    bool recovery_=false;
    unsigned recent_=0, poolSize_=2;
    winrt::handle deadline_;
    int64_t frequency_=0, previous_=0;
    // SystemRelativeTime uses 100 ns units. Establish agreement once on a
    // fresh frame. A stale sample is not evidence that the clock has reset.
    static constexpr int64_t ticksPerSecond_=10000000;
    static constexpr int64_t staleLimit_=24*ticksPerSecond_/1000;
    bool clockObserved_=false;
    unsigned sampleCountdown_=0;
    // Learn the source cadence, not the configured output cap. Check the pool
    // once just after a missed refresh, then revert to the normal watchdog.
    // No extra thread, timer tick changes, or speculative busy polling.
    unsigned regular_=0;
    int64_t periodUs_=0;
    void observeCadence(int64_t now) noexcept {
        if (!recovery_ || !previous_ || !frequency_) return;
        const int64_t dt=now-previous_;
        if (dt<=0 || dt>frequency_/100) { regular_=0; return; }
        const int64_t us=dt*1000000/frequency_;
        if (us<3400 || us>7000) { regular_=0; return; }
        if (!regular_ || us<periodUs_-600 || us>periodUs_+600) {
            periodUs_=us;
            regular_=1;
        } else {
            periodUs_+=(us-periodUs_)/8;
            if (regular_<8) ++regular_;
        }
    }
    DWORD waitImage(DWORD limit) noexcept {
        HANDLE signal=event_->signal.get();
        if(limit<16 && deadline_) {
            LARGE_INTEGER due{};
            due.QuadPart=-10000LL*limit;
            if (regular_>=8 && recent_==3) {
                const auto elapsed=counter()-previous_;
                if (elapsed>=0 && elapsed<frequency_/100) {
                    const auto left=periodUs_+300-elapsed*1000000/frequency_;
                    if (left>=500 && left<8000) due.QuadPart=-10*left;
                }
            }
            last.timeoutUs=static_cast<DWORD>(-due.QuadPart/10);
            if(SetWaitableTimer(deadline_.get(),&due,0,nullptr,nullptr,FALSE)) {
                const HANDLE events[]={signal,deadline_.get()};
                const DWORD status=WaitForMultipleObjects(2,events,FALSE,16);
                return status==WAIT_OBJECT_0+1 ? WAIT_TIMEOUT : status;
            }
        }
        last.timeoutUs=1000*limit;
        return WaitForSingleObject(signal,limit);
    }
    capture::Direct3D11CaptureFramePool pool_{nullptr};
    capture::GraphicsCaptureSession session_{nullptr};
    capture::Direct3D11CaptureFrame frame_{nullptr};
    winrt::event_token token_{};
    winrt::Windows::Graphics::SizeInt32 size_{}, surface_{};
    capture::GraphicsCaptureItem item_{nullptr};
    CaptureAxis x_{}, y_{};
public:
    unsigned contentWidth() const noexcept { return unsigned(size_.Width); }
    unsigned contentHeight() const noexcept { return unsigned(size_.Height); }
    CaptureAxis xAxis() const noexcept { return x_; }
    CaptureAxis yAxis() const noexcept { return y_; }
    struct Observation {
        int64_t cb=0, wake=0, got=0, drained=0, selected=0, request=0, resource=0, relative=0;
        uint64_t count=0;
        DWORD notifier=0, status=0, timeoutUs=0;
        int64_t firstRelative=0;
        bool empty=false, expired=false;
        bool stable=false;
    } last;
    NdiMonitorCapture(const NdiMonitorCapture&)=delete;
    NdiMonitorCapture& operator=(const NdiMonitorCapture&)=delete;
    NdiMonitorCapture(ID3D11Device* device,HMONITOR screen, HWND window=nullptr, bool trace=false, int fps=0, unsigned buffers=2,
                      unsigned cropWidth=0, unsigned cropHeight=0)
    {
        using namespace winrt;
        event_=std::make_shared<Notification>();
        if(!event_->signal) throw_last_error();
        timing_=trace;
        recovery_=fps>=120;
        LARGE_INTEGER freq{};
        if(QueryPerformanceFrequency(&freq)) frequency_=freq.QuadPart;
        if(recovery_) deadline_.attach(CreateWaitableTimerExW(nullptr,nullptr,
            CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_MODIFY_STATE|SYNCHRONIZE));
        auto api=get_activation_factory<capture::GraphicsCaptureItem,IGraphicsCaptureItemInterop>();
        capture::GraphicsCaptureItem item{nullptr};
        if(window)
            check_hresult(api->CreateForWindow(window,guid_of<capture::GraphicsCaptureItem>(),put_abi(item)));
        else
            check_hresult(api->CreateForMonitor(screen,guid_of<capture::GraphicsCaptureItem>(),put_abi(item)));
        size_=item.Size();
        if (size_.Width<=0 || size_.Height<=0 || ((cropWidth==0) != (cropHeight==0)))
            throw_hresult(E_INVALIDARG);
        x_=captureAxis(contentWidth(),cropWidth);
        y_=captureAxis(contentHeight(),cropHeight);
        surface_={int(x_.extent),int(y_.extent)};
        if (cropWidth || cropHeight) item_=item;
        com_ptr<IDXGIDevice> dx;
        check_hresult(device->QueryInterface(IID_PPV_ARGS(dx.put())));
        com_ptr<::IInspectable> native;
        check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dx.get(),native.put()));
        auto d3d=native.as<graphics::Direct3D11::IDirect3DDevice>();
        const auto format=graphics::DirectXPixelFormat::B8G8R8A8UIntNormalized;
        if (buffers<1 || buffers>3) throw_hresult(E_INVALIDARG);
        poolSize_=buffers;
        pool_=capture::Direct3D11CaptureFramePool::CreateFreeThreaded(d3d,format,int(poolSize_),surface_);
        session_=pool_.CreateCaptureSession(item);
        session_.IsCursorCaptureEnabled(false);
        if(session_.IsCursorCaptureEnabled()) throw_hresult(E_NOTIMPL);
        token_=pool_.FrameArrived([event=event_,trace](auto const&,auto const&) noexcept {
            if(trace) {
                event->tick.store(counter(),std::memory_order_relaxed);
                event->thread.store(GetCurrentThreadId(),std::memory_order_relaxed);
                event->count.fetch_add(1,std::memory_order_release);
            }
            SetEvent(event->signal.get());
        });
        session_.StartCapture();
    }
    ~NdiMonitorCapture()
    {
        release();
        try { pool_.FrameArrived(token_); } catch (...) {}
        try { session_.Close(); } catch (...) {}
        try { pool_.Close(); } catch (...) {}
    }
    HRESULT release() noexcept
    {
        auto old=std::exchange(frame_,nullptr);
        try { if(old) old.Close(); return S_OK; }
        catch (...) { return winrt::to_hresult(); }
    }
    // Only unwrap a surface that survives cadence selection. FrameGuard
    // retains the pool frame until all crop commands have been submitted.
    HRESULT texture(ID3D11Texture2D** result) noexcept
    {
        try {
            if(timing_) last.request=counter();
            auto access=frame_.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
            HRESULT hr=access->GetInterface(IID_PPV_ARGS(result));
            if(timing_ && SUCCEEDED(hr)) last.resource=counter();
            return hr;
        } catch (...) { return winrt::to_hresult(); }
    }
    HRESULT acquire(DXGI_OUTDUPL_FRAME_INFO& info) noexcept
    {
        try {
            // At high rates a notification may be coalesced or delayed.
            // Inspect the pool only on a missed deadline, never spin on idle.
            const DWORD limit=recovery_ && recent_ ? 8u : 16u;
            last.expired=false;
            auto status=waitImage(limit);
            if(timing_) {
                last.wake=counter();
                last.status=status;
                last.empty=false;
                last.firstRelative=0;
                last.count=event_->count.load(std::memory_order_acquire);
                last.cb=event_->tick.load(std::memory_order_relaxed);
                last.notifier=event_->thread.load(std::memory_order_relaxed);
            }
            if(status==WAIT_TIMEOUT) {
                if(recent_) --recent_;
            } else if(status!=WAIT_OBJECT_0) return E_FAIL;
            frame_=pool_.TryGetNextFrame();
            if(!frame_) {
                if(timing_) last.empty=true;
                return DXGI_ERROR_WAIT_TIMEOUT;
            }
            recent_=3;
            if(timing_) last.got=counter();
            // Do not drain indefinitely under continuous arrivals.
            unsigned selectedCount=1;
            while (selectedCount<poolSize_) {
                auto newer=pool_.TryGetNextFrame();
                if (!newer) break;
                if(timing_ && selectedCount==1) try { last.firstRelative=frame_.SystemRelativeTime().count(); } catch (...) {}
                frame_.Close();
                frame_=std::move(newer);
                ++selectedCount;
            }
            if(timing_) last.drained=counter();
            auto size=frame_.ContentSize();
            // Some runtimes may report the clipped extent. Accept that only
            // while the live item still matches the original coordinates.
            if (item_ && (size.Width!=size_.Width || size.Height!=size_.Height) &&
                size.Width==surface_.Width && size.Height==surface_.Height)
                size=item_.Size();
            if(size.Width!=size_.Width || size.Height!=size_.Height) {
                release();
                return DXGI_ERROR_ACCESS_LOST;
            }
            const auto now=counter();
            // Only consult the compositor clock at startup, in diagnostics or
            // after a long gap. Never subtract a future timestamp as an age.
            observeCadence(now);
            const auto prior=std::exchange(previous_,now);
            const bool gap=recovery_ && prior && frequency_ && now-prior>=frequency_/50;
            int64_t relative=0;
            // Retry alignment after an invalid sample without calling into
            // WinRT on every frame. Trace mode must not change this decision.
            const bool calibrate=recovery_ && !clockObserved_ && !sampleCountdown_;
            if(sampleCountdown_) --sampleCountdown_;
            if(timing_ || gap || calibrate) try {
                relative=frame_.SystemRelativeTime().count();
            } catch (...) {}
            bool expired=false;
            if(calibrate) sampleCountdown_=31;
            if(relative>0 && frequency_>0 && (gap || calibrate)) {
                const auto age=now/frequency_*ticksPerSecond_+
                    now%frequency_*ticksPerSecond_/frequency_-relative;
                expired=clockObserved_ && gap && age>staleLimit_ && age<ticksPerSecond_;
                if(age>=-200000 && age<=staleLimit_) clockObserved_=true;
                else if(age>=ticksPerSecond_ || age<=-ticksPerSecond_) clockObserved_=false;
            }
            if(timing_) {
                last.selected=now;
                last.request=last.resource=0;
                last.stable=status==WAIT_OBJECT_0 && last.count==event_->count.load(std::memory_order_acquire) &&
                    last.cb==event_->tick.load(std::memory_order_relaxed) && last.cb<=last.wake;
                last.relative=relative;
            }
            last.expired=expired;
            if(expired) {
                info.AccumulatedFrames=selectedCount;
                const HRESULT hr=release();
                return FAILED(hr) ? hr : DXGI_ERROR_WAIT_TIMEOUT;
            }
            // WGC SystemRelativeTime can be in the future. This is a receive
            // marker, never a DXGI present or proof that pixels are distinct.
            QueryPerformanceCounter(&info.LastPresentTime);
            info.AccumulatedFrames=selectedCount;
            return S_OK;
        } catch (...) {
            auto hr=winrt::to_hresult();
            release();
            return hr;
        }
    }
};
}

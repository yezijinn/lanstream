#pragma once
// Cooperative capture of an explicit center crop, before Present. No desktop
// access or process instrumentation. See docs/高刷桌面采集.md for ABI v2.
#include <windows.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <cwchar>
#include <cstdint>

namespace ether_stream::surface {
using Microsoft::WRL::ComPtr;
struct Handle {
    HANDLE value = nullptr;
    Handle() = default;
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { if(value) CloseHandle(value); }
};
struct Names {
    wchar_t texture[96]{}, request[96]{}, ready[96]{}, reader[96]{};
    Names(DWORD pid, HWND window) {
        const auto id = static_cast<unsigned long long>(reinterpret_cast<ULONG_PTR>(window));
        swprintf_s(texture,L"Local\\LanStream.Frame2.%lu.%llu.texture",pid,id);
        swprintf_s(request,L"Local\\LanStream.Frame2.%lu.%llu.request",pid,id);
        swprintf_s(ready,L"Local\\LanStream.Frame2.%lu.%llu.ready",pid,id);
        swprintf_s(reader,L"Local\\LanStream.Frame2.%lu.%llu.reader",pid,id);
    }
};
#define LS_SURFACE_TRY(expr) do { const HRESULT status_=(expr); if(FAILED(status_)) return status_; } while(false)

// One writer, one reader, one outstanding ticket. The writer sees a new
// request only after the previous consumer has finished GPU readback.
class Publisher {
    Handle requestName_, readyName_, textureName_;
    ComPtr<ID3D12Fence> request_, ready_;
    ComPtr<ID3D12Resource> crop_;
    ComPtr<ID3D11Texture2D> texture_;
    ComPtr<ID3D11Fence> ready11_;
    ComPtr<ID3D11DeviceContext4> context_;
    UINT64 last_=0;
    UINT side_=0;
public:
    HRESULT start(ID3D11Device* device, HWND window, UINT side) {
        DWORD owner=0;
        if(!device || !side || crop_ || !GetWindowThreadProcessId(window,&owner) ||
           owner!=GetCurrentProcessId()) return E_INVALIDARG;
        Names names(owner,window);
        ComPtr<IDXGIDevice> dx;
        ComPtr<IDXGIAdapter> adapter;
        ComPtr<ID3D12Device> gpu;
        ComPtr<ID3D11Device5> d;
        LS_SURFACE_TRY(device->QueryInterface(IID_PPV_ARGS(&dx)));
        LS_SURFACE_TRY(dx->GetAdapter(&adapter));
        LS_SURFACE_TRY(D3D12CreateDevice(adapter.Get(),D3D_FEATURE_LEVEL_11_0,IID_PPV_ARGS(&gpu)));
        LS_SURFACE_TRY(device->QueryInterface(IID_PPV_ARGS(&d)));
        ComPtr<ID3D11DeviceContext> context;
        device->GetImmediateContext(&context);
        LS_SURFACE_TRY(context.As(&context_));
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width=desc.Height=side;
        desc.DepthOrArraySize=desc.MipLevels=1;
        desc.SampleDesc.Count=1;
        desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.Flags=D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS | D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type=D3D12_HEAP_TYPE_DEFAULT;
        LS_SURFACE_TRY(gpu->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_SHARED,&desc,
            D3D12_RESOURCE_STATE_COMMON,nullptr,IID_PPV_ARGS(&crop_)));
        LS_SURFACE_TRY(gpu->CreateSharedHandle(crop_.Get(),nullptr,GENERIC_ALL,names.texture,&textureName_.value));
        LS_SURFACE_TRY(d->OpenSharedResource1(textureName_.value,IID_PPV_ARGS(&texture_)));
        LS_SURFACE_TRY(gpu->CreateFence(0,D3D12_FENCE_FLAG_SHARED,IID_PPV_ARGS(&ready_)));
        LS_SURFACE_TRY(gpu->CreateSharedHandle(ready_.Get(),nullptr,GENERIC_ALL,names.ready,&readyName_.value));
        LS_SURFACE_TRY(d->OpenSharedFence(readyName_.value,IID_PPV_ARGS(&ready11_)));
        LS_SURFACE_TRY(gpu->CreateFence(0,D3D12_FENCE_FLAG_SHARED,IID_PPV_ARGS(&request_)));
        LS_SURFACE_TRY(gpu->CreateSharedHandle(request_.Get(),nullptr,GENERIC_ALL,names.request,&requestName_.value));
        side_=side;
        return S_OK;
    }

    // Call on the render thread with a BGRA8 resource from the same device.
    // No flush here: the caller follows this with Present or its own Flush.
    HRESULT publish(ID3D11Texture2D* frame) {
        if(!side_ || !frame) return E_INVALIDARG;
        const auto ticket=request_->GetCompletedValue();
        if(ticket==last_) return S_FALSE;
        if(ticket==UINT64_MAX || ticket<last_) return DXGI_ERROR_DEVICE_REMOVED;
        D3D11_TEXTURE2D_DESC desc{};
        frame->GetDesc(&desc);
        if(desc.Width<side_ || desc.Height<side_ || desc.SampleDesc.Count!=1 ||
           desc.Format!=DXGI_FORMAT_B8G8R8A8_UNORM) return E_INVALIDARG;
        const UINT x=(desc.Width-side_)/2, y=(desc.Height-side_)/2;
        const D3D11_BOX box{x,y,0,x+side_,y+side_,1};
        context_->CopySubresourceRegion(texture_.Get(),0,0,0,0,frame,0,&box);
        LS_SURFACE_TRY(context_->Signal(ready11_.Get(),ticket));
        last_=ticket;
        return S_OK;
    }
};

class Reader {
    Handle unique_, event_;
    ComPtr<ID3D12Resource> texture_;
    ComPtr<ID3D12Fence> request_, ready_;
    UINT64 ticket_=0;
    bool pending_=false;
    template<class T>
    static HRESULT open(ID3D12Device* device,LPCWSTR name,ComPtr<T>& result) {
        Handle h;
        LS_SURFACE_TRY(device->OpenSharedHandleByName(name,GENERIC_ALL,&h.value));
        return device->OpenSharedHandle(h.value,IID_PPV_ARGS(&result));
    }
public:
    HRESULT start(ID3D12Device* device, DWORD pid, HWND window, UINT side) {
        DWORD owner=0;
        if(!device || !pid || !side || unique_.value ||
            !GetWindowThreadProcessId(window,&owner) || owner!=pid) return E_INVALIDARG;
        Names names(pid,window);
        unique_.value=CreateMutexW(nullptr,FALSE,names.reader);
        if(!unique_.value) return HRESULT_FROM_WIN32(GetLastError());
        if(GetLastError()==ERROR_ALREADY_EXISTS) {
            CloseHandle(unique_.value);
            unique_.value=nullptr;
            return HRESULT_FROM_WIN32(ERROR_BUSY);
        }
        event_.value=CreateEventW(nullptr,FALSE,FALSE,nullptr);
        if(!event_.value) return HRESULT_FROM_WIN32(GetLastError());
        LS_SURFACE_TRY(open(device,names.request,request_));
        LS_SURFACE_TRY(open(device,names.ready,ready_));
        LS_SURFACE_TRY(open(device,names.texture,texture_));
        const auto desc=texture_->GetDesc();
        if(desc.Dimension!=D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.Width!=side || desc.Height!=side ||
           desc.Format!=DXGI_FORMAT_B8G8R8A8_UNORM || desc.SampleDesc.Count!=1 ||
           desc.MipLevels!=1 || desc.DepthOrArraySize!=1 ||
           !(desc.Flags&D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS)) return E_INVALIDARG;
        ticket_=request_->GetCompletedValue();
        return ticket_==UINT64_MAX ? DXGI_ERROR_DEVICE_REMOVED : S_OK;
    }
    ID3D12Resource* texture() const noexcept { return texture_.Get(); }
    // One event registration per ticket, even on a paused source. Never queue
    // a GPU wait for an unconfirmed signal from another process.
    HRESULT acquire(DXGI_OUTDUPL_FRAME_INFO& info) noexcept {
        if(!pending_) {
            if(ticket_>=UINT64_MAX-1) return E_FAIL;
            LS_SURFACE_TRY(ready_->SetEventOnCompletion(++ticket_,event_.value));
            LS_SURFACE_TRY(request_->Signal(ticket_));
            pending_=true;
        }
        const DWORD status=WaitForSingleObject(event_.value,16);
        if(status==WAIT_TIMEOUT) return DXGI_ERROR_WAIT_TIMEOUT;
        if(status!=WAIT_OBJECT_0 || ready_->GetCompletedValue()!=ticket_) return E_FAIL;
        pending_=false;
        QueryPerformanceCounter(&info.LastPresentTime);
        info.AccumulatedFrames=1;
        return S_OK;
    }
    HRESULT orderCopy(ID3D12CommandQueue* queue) const noexcept {
        return queue->Wait(ready_.Get(),ticket_);
    }
};
#undef LS_SURFACE_TRY
} // namespace ether_stream::surface

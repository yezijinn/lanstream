// Timing probe for a second D3D11 context. Never acquires the desktop.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11_4.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstdint>
#include <vector>
using Microsoft::WRL::ComPtr;
static UINT64 qpc() {
    LARGE_INTEGER x;
    QueryPerformanceCounter(&x);
    return x.QuadPart;
}
#include "gpu_interval.h"

int main(int argc,char** argv) {
    // Idle probe, or actual staging reads with different packet priorities.
    if(argc>2) return 1;
    const int priority=argc==2 ? atoi(argv[1]) : 0;
    if(priority < -5 || priority > 5) return 1;
    LARGE_INTEGER rate;
    QueryPerformanceFrequency(&rate);
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    if (FAILED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,0,nullptr,0,
                                  D3D11_SDK_VERSION,&device,nullptr,&ctx))) return 1;
    ComPtr<IDXGIDevice> dx;
    ComPtr<IDXGIAdapter> adapter;
    if (FAILED(device.As(&dx)) || FAILED(dx->GetAdapter(&adapter))) return 2;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width=2560; desc.Height=1440;
    desc.MipLevels=desc.ArraySize=desc.SampleDesc.Count=1;
    desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.BindFlags=D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> surface;
    ComPtr<ID3D11RenderTargetView> target;
    if (FAILED(device->CreateTexture2D(&desc,nullptr,&surface)) ||
        FAILED(device->CreateRenderTargetView(surface.Get(),nullptr,&target))) return 3;
    // Optional independent context to issue a crop, with no shell access.
    ComPtr<ID3D11Device> copy;
    ComPtr<ID3D11DeviceContext> q;
    ComPtr<ID3D11Texture2D> input, staging;
    ComPtr<ID3D11DeviceContext3> flush;
    HANDLE signal=nullptr;
    if(argc==2) {
        if(FAILED(D3D11CreateDevice(adapter.Get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,0,nullptr,0,
                                    D3D11_SDK_VERSION,&copy,nullptr,&q)) || FAILED(q.As(&flush)))return 10;
        ComPtr<IDXGIDevice> job;
        if(FAILED(copy.As(&job)) || FAILED(job->SetGPUThreadPriority(priority)))return 11;
        INT seen=0;
        if(FAILED(job->GetGPUThreadPriority(&seen)) || seen!=priority)return 11;
        std::vector<uint32_t> image(2560*1440,0xff383838u);
        D3D11_SUBRESOURCE_DATA initial{image.data(),2560*4,0};
        if(FAILED(copy->CreateTexture2D(&desc,&initial,&input)))return 12;
        desc.Width=desc.Height=320;
        desc.BindFlags=0;desc.Usage=D3D11_USAGE_STAGING;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        if(FAILED(copy->CreateTexture2D(&desc,nullptr,&staging)))return 13;
        signal=CreateEventW(nullptr,FALSE,FALSE,nullptr);
        if(!signal)return 14;
    }
    GpuInterval time;
    if (!time.open(adapter.Get(),device.Get(),ctx.Get())) return 4;
    const D3D11_BOX crop{1120,560,0,1440,880,1};
    const float backdrop[]={0.02f,0.02f,0.02f,1.f};
    std::vector<uint32_t> bytes(320*320,0xff404040u);
    constexpr UINT frames=960;
    struct Record { UINT64 start, flushed, copyStart, copyEnd; };
    std::vector<Record> stamp(frames);
    HANDLE timer=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS);
    if (!timer) return 5;
    const auto first=qpc();
    for (UINT i=0;i<frames;++i) {
        const auto next=first+i*UINT64(rate.QuadPart)/240;
        auto now=qpc();
        if (now<next) {
            LARGE_INTEGER gap;
            gap.QuadPart=-static_cast<LONGLONG>((next-now)*10000000/rate.QuadPart+1);
            if(!SetWaitableTimer(timer,&gap,0,nullptr,nullptr,FALSE) ||
               WaitForSingleObject(timer,500)!=WAIT_OBJECT_0) return 6;
        }
        if (GetAsyncKeyState(VK_F1)&32768) return 7;
        bytes[i]=i;
        stamp[i].start=qpc();
        time.begin();
        ctx->ClearRenderTargetView(target.Get(),backdrop);
        ctx->UpdateSubresource(surface.Get(),0,&crop,bytes.data(),320*4,0);
        time.end();
        ctx->Flush();
        stamp[i].flushed=qpc();
        time.record(i+1);
        if (q) {
            // Reproduce a previous frame readback in the second half of
            // this slot. Keep the source phase and cadence identical.
            const auto at=next+UINT64(rate.QuadPart)/480;
            const auto clock=qpc();
            if(clock<at) {
                LARGE_INTEGER gap;
                gap.QuadPart=-static_cast<LONGLONG>((at-clock)*10000000/rate.QuadPart+1);
                if(!SetWaitableTimer(timer,&gap,0,nullptr,nullptr,FALSE) ||
                   WaitForSingleObject(timer,500)!=WAIT_OBJECT_0)return 15;
            }
            stamp[i].copyStart=qpc();
            q->CopySubresourceRegion(staging.Get(),0,0,0,0,input.Get(),0,&crop);
            flush->Flush1(D3D11_CONTEXT_TYPE_ALL,signal);
            if(WaitForSingleObject(signal,500)!=WAIT_OBJECT_0)return 16;
            D3D11_MAPPED_SUBRESOURCE map{};
            if(FAILED(q->Map(staging.Get(),0,D3D11_MAP_READ,0,&map)))return 17;
            const auto pixel=*static_cast<const uint32_t*>(map.pData);
            q->Unmap(staging.Get(),0);
            if(pixel!=0xff383838u)return 18;
            stamp[i].copyEnd=qpc();
        }
    }
    if(signal)CloseHandle(signal);
    CloseHandle(timer);
    if(!time.close())return 8;
    std::puts("id,start,flushed,hz,copyStart,copyEnd");
    for (UINT i=0;i<frames;++i)
        std::printf("%u,%llu,%llu,%lld,%llu,%llu\n",i+1,stamp[i].start,stamp[i].flushed,rate.QuadPart,stamp[i].copyStart,stamp[i].copyEnd);
    return 0;
}

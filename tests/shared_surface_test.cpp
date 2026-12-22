#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "../src/sender/ndi_copy_queue.h"
#include <cstdio>
#include <thread>
#include <atomic>

#define VERIFY(x) do { if(!(x)) { std::printf("failed at line %d\n",__LINE__); return 1; } } while(false)
int main() {
    using namespace ether_stream::surface;
    HWND window=CreateWindowExW(0,L"STATIC",L"surface test",WS_POPUP,0,0,8,8,nullptr,nullptr,nullptr,nullptr);
    VERIFY(window);
    ComPtr<ID3D11Device> dev[2];
    ComPtr<ID3D11DeviceContext> ctx[2];
    for(int i=0;i<2;++i) {
        VERIFY(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT,nullptr,0,D3D11_SDK_VERSION,&dev[i],nullptr,&ctx[i])));
    }
    ComPtr<IDXGIDevice> dx;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<ID3D12Device> gpu;
    VERIFY(SUCCEEDED(dev[1].As(&dx)) && SUCCEEDED(dx->GetAdapter(&adapter)));
    VERIFY(SUCCEEDED(D3D12CreateDevice(adapter.Get(),D3D_FEATURE_LEVEL_11_0,IID_PPV_ARGS(&gpu))));
    DWORD pid=GetCurrentProcessId();
    { Reader absent; VERIFY(FAILED(absent.start(gpu.Get(),pid,window,4))); }
    Publisher pub;
    VERIFY(pub.start(dev[0].Get(),window,4)==S_OK);
    { Reader wrong; VERIFY(FAILED(wrong.start(gpu.Get(),pid,window,8))); }
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width=desc.Height=8;
    desc.MipLevels=desc.ArraySize=desc.SampleDesc.Count=1;
    desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
    ComPtr<ID3D11Texture2D> src;
    VERIFY(SUCCEEDED(dev[0]->CreateTexture2D(&desc,nullptr,&src)));
    desc.Width=desc.Height=4;

    VERIFY(pub.publish(src.Get())==S_FALSE);
    // A rejected reader must not keep the name alive after the owner exits.
    {
        Reader next;
        {
            Reader old;
            VERIFY(old.start(gpu.Get(),pid,window,4)==S_OK);
            VERIFY(next.start(gpu.Get(),pid,window,4)==HRESULT_FROM_WIN32(ERROR_BUSY));
            DXGI_OUTDUPL_FRAME_INFO info{};
            VERIFY(old.acquire(info)==DXGI_ERROR_WAIT_TIMEOUT);
            VERIFY(old.acquire(info)==DXGI_ERROR_WAIT_TIMEOUT);
        }
        VERIFY(next.start(gpu.Get(),pid,window,4)==S_OK);
        DXGI_OUTDUPL_FRAME_INFO info{};
        VERIFY(next.acquire(info)==DXGI_ERROR_WAIT_TIMEOUT);
        UINT zeros[64]{};
        ctx[0]->UpdateSubresource(src.Get(),0,nullptr,zeros,8*4,0);
        VERIFY(pub.publish(src.Get())==S_OK);
        ctx[0]->Flush();
        HRESULT result=DXGI_ERROR_WAIT_TIMEOUT;
        for(unsigned retry=0;retry<20 && result==DXGI_ERROR_WAIT_TIMEOUT;++retry)
            result=next.acquire(info);
        VERIFY(result==S_OK);
    }
    auto check=[&]() {
        Reader r;
        ether_stream::NdiCopyQueue queue;
        const auto hr=queue.init(adapter.Get(),ctx[1].Get(),4,4,false,&r,pid,window);
        if(hr!=S_OK) std::printf("open %08x\n",unsigned(hr));
        VERIFY(hr==S_OK);
        Reader duplicate;
        VERIFY(FAILED(duplicate.start(gpu.Get(),pid,window,4)));
        DXGI_OUTDUPL_FRAME_INFO info{};
        VERIFY(r.texture());
        unsigned last=0;
        for(unsigned frame=0;frame<32;++frame) {
            HRESULT received=DXGI_ERROR_WAIT_TIMEOUT;
            for(int retry=0;retry<6 && received==DXGI_ERROR_WAIT_TIMEOUT;++retry) received=r.acquire(info);
            VERIFY(received==S_OK && r.texture() && info.AccumulatedFrames==1);
            bool fresh=true;
            std::shared_ptr<ether_stream::NdiSlot> slot;
            D3D11_BOX box{0,0,0,4,4,1};
            VERIFY(queue.read(nullptr,desc,box,slot,fresh,true,&r)==S_OK && !fresh && slot);
            VERIFY(queue.finishRead()==S_OK && slot->wait()==S_OK);
            const auto* first=slot->pixels;
            const UINT value=*reinterpret_cast<const UINT*>(first);
            VERIFY(value>last && value%64==18);
            last=value;
            for(unsigned y=0;y<4;++y) for(unsigned x=0;x<4;++x)
                VERIFY(reinterpret_cast<const UINT*>(first+slot->pitch*y)[x]==value+y*8+x);

        }
        return 0;
    };
    std::atomic<bool> done{false},failed{false};
    std::thread writer([&]() {
        for(UINT n=1; !done; ++n) {
            UINT pixels[64];
            for(UINT i=0;i<64;++i) pixels[i]=n*64+i;
            ctx[0]->UpdateSubresource(src.Get(),0,nullptr,pixels,8*4,0);
            if(FAILED(pub.publish(src.Get()))) { failed=true;break; }
            ctx[0]->Flush();
            Sleep(1);
        }
    });
    const int result=check() || check();
    done=true;
    writer.join();
    DestroyWindow(window);
    VERIFY(!failed && !result);
    std::puts("PASS no source, size mismatch, single reader, reconnect, centered pixels and ordering");
    return 0;
}

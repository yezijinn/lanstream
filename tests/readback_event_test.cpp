#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "../src/sender/readback_event.h"
#include <cassert>
#include <vector>
#include <cstdio>

static void check(bool fence) {
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context,deferred;
    assert(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,
                                      D3D11_SDK_VERSION,&device,nullptr,&context)));
    assert(SUCCEEDED(device->CreateDeferredContext(0,&deferred)));
    ether_stream::ReadbackEvent event;
    assert(!event.complete() && !event.submit());
    assert(!event.init(nullptr) && !event.init(deferred.Get()));
    assert(event.init(context.Get(),fence) && !event.init(context.Get(),fence));
    assert(event.active());
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width=321; desc.Height=319;
    desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.ArraySize=desc.MipLevels=desc.SampleDesc.Count=1;
    ComPtr<ID3D11Texture2D> gpu,cpu;
    assert(SUCCEEDED(device->CreateTexture2D(&desc,nullptr,&gpu)));
    desc.Usage=D3D11_USAGE_STAGING;
    desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    assert(SUCCEEDED(device->CreateTexture2D(&desc,nullptr,&cpu)));
    std::vector<unsigned> v(desc.Width*desc.Height);
    for(unsigned n=0;n<256;++n) {
        for(unsigned i=0;i<v.size();++i) v[i]=(n<<22)+i;
        context->UpdateSubresource(gpu.Get(),0,nullptr,v.data(),desc.Width*4,0);
        context->CopyResource(cpu.Get(),gpu.Get());
        assert(event.submit() && !event.active() && !event.submit());
        assert(event.complete() && !event.complete());
        D3D11_MAPPED_SUBRESOURCE map{};
        assert(SUCCEEDED(context->Map(cpu.Get(),0,D3D11_MAP_READ,0,&map)));
        for(unsigned y=0;y<desc.Height;++y)
            assert(!memcmp(static_cast<const BYTE*>(map.pData)+map.RowPitch*y,
                           v.data()+desc.Width*y,desc.Width*4));
        context->Unmap(cpu.Get(),0);
    }
    std::printf("D3D11 %s: 256 distinct frames, row pitch and lifecycle OK\n",fence ? "fence" : "event");
}

int main() {
    check(false);
    check(true);
}

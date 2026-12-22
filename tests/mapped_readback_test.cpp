#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "../src/sender/mapped_readback.h"
#include <cassert>
#include <cstring>
#include <thread>
#include <vector>
#include <cstdio>

int main() {
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx;
    assert(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,
                                      D3D11_SDK_VERSION,&device,nullptr,&ctx)));
    for (bool overlap : {false,true}) for (const UINT side : {193u,320u,352u,512u}) {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width=desc.Height=side;
        desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.ArraySize=desc.MipLevels=desc.SampleDesc.Count=1;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> image;
        assert(SUCCEEDED(device->CreateTexture2D(&desc,nullptr,&image)));
        ether_stream::MappedReadback pool;
        assert(!pool.acquire());
        assert(FAILED(pool.init(device.Get(),ctx.Get(),desc)));
        desc.Usage=D3D11_USAGE_STAGING;
        desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        assert(SUCCEEDED(pool.init(device.Get(),ctx.Get(),desc)));
        assert(FAILED(pool.init(device.Get(),ctx.Get(),desc)));
        std::vector<uint32_t> data(size_t(side)*side);
        auto frame=[&](UINT n) {
            auto lease=pool.acquire(overlap);
            assert(lease && !lease->bytes);
            for (UINT i=0;i<data.size();++i) data[i]=i+1234567u*n;
            ctx->UpdateSubresource(image.Get(),0,nullptr,data.data(),side*4,0);
            ctx->CopyResource(lease->image.Get(),image.Get());
            ctx->Flush();
            D3D11_MAPPED_SUBRESOURCE view{};
            assert(SUCCEEDED(ctx->Map(lease->image.Get(),0,D3D11_MAP_READ,0,&view)));
            assert(view.RowPitch>=side*4u);
            lease->bytes=static_cast<const uint8_t*>(view.pData);
            if (overlap) pool.reclaim();
            assert(lease->bytes);
            return std::make_pair(std::move(lease),view.RowPitch);
        };
        auto check=[=](const auto& item, UINT n) {
            for (UINT i=0;i<side;++i) {
                const auto* p=reinterpret_cast<const uint32_t*>(item.first->bytes+size_t(i)*item.second);
                for (UINT j=0;j<side;++j) assert(p[j]==i*side+j+1234567u*n);
            }
        };
        auto pinned=frame(0), queued=frame(1);
        for (UINT i=2;i<66;++i) {
            auto next=frame(i);
            assert(!pool.acquire());
            check(pinned,0);
            check(queued,i-1);
            queued=std::move(next);
            check(queued,i);
        }
        std::thread consumer([&, held=std::move(pinned)]{check(held,0);});
        check(queued,65);
        consumer.join();
        auto final=frame(66);
        check(final,66);
        check(queued,65);
        if (!overlap) continue;
        auto* old=final.first.get();
        final.first.reset();
        auto other=frame(67);
        assert(!old->bytes && other.first.get()!=old);
        check(other,67);
        check(queued,65);
        final=frame(66);
        check(final,66);
        check(queued,65);
    }
    std::puts("544 readbacks: immediate/deferred unmap, pitch, dropped queue, pinned consumer and shutdown OK");
}

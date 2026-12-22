// Development-only probe: one primary desktop crop. No CPU mapping, storage or network.
#include <cstdio>
#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_5.h>
#include <windows.h>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;
#define CHECK(x)                                                                                                       \
    {                                                                                                                  \
        HRESULT hres = (x);                                                                                            \
        if (FAILED(hres))                                                                                              \
        {                                                                                                              \
            printf("%d hr=%08X\n", __LINE__, unsigned(hres));                                                          \
            return 2;                                                                                                  \
        }                                                                                                              \
    }
int probe(IDXGIAdapter *pick, UINT index)
{
    ComPtr<ID3D11Device> a;
    ComPtr<ID3D11DeviceContext> ctx;
    CHECK(D3D11CreateDevice(pick, D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                            D3D11_SDK_VERSION, &a, nullptr, &ctx))
    ComPtr<IDXGIDevice> dx;
    CHECK(a.As(&dx))
    ComPtr<IDXGIAdapter> ad;
    CHECK(dx->GetAdapter(&ad))
    ComPtr<IDXGIOutput> out;
    CHECK(ad->EnumOutputs(index, &out))
    ComPtr<IDXGIOutput5> o;
    CHECK(out.As(&o))
    ComPtr<ID3D12Device> b;
    CHECK(D3D12CreateDevice(ad.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&b)))
    DXGI_FORMAT fmt = DXGI_FORMAT_B8G8R8A8_UNORM;
    ComPtr<IDXGIOutputDuplication> dup;
    HRESULT hr1 = o->DuplicateOutput1(a.Get(), 0, 1, &fmt, &dup);
    if (FAILED(hr1))
    {
        printf("dup1=%08X ", unsigned(hr1));
        CHECK(o->DuplicateOutput(a.Get(), &dup))
    }
    struct FrameGuard
    {
        IDXGIOutputDuplication *owner;
        ~FrameGuard()
        {
            if (owner)
                owner->ReleaseFrame();
        }
    };
    DXGI_OUTDUPL_FRAME_INFO info{};
    ComPtr<IDXGIResource> frame;
    CHECK(dup->AcquireNextFrame(1000, &info, &frame))
    FrameGuard guard{dup.Get()};
    ComPtr<ID3D11Texture2D> t;
    CHECK(frame.As(&t))
    D3D11_TEXTURE2D_DESC d{};
    t->GetDesc(&d);
    ComPtr<IDXGIResource1> v;
    CHECK(frame.As(&v))
    HANDLE legacy = nullptr, nt = nullptr;
    HRESULT r = frame->GetSharedHandle(&legacy),
            s = v->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ, nullptr, &nt);
    printf("surface=%ux%u misc=%08X legacy=%08X nt=%08X\n", d.Width, d.Height, d.MiscFlags, unsigned(r), unsigned(s));
    CHECK(s)
    {
        ComPtr<ID3D12Resource> shared;
        HRESULT hr = b->OpenSharedHandle(nt, IID_PPV_ARGS(&shared));
        printf("open12=%08X\n", unsigned(hr));
        CloseHandle(nt);
        if (FAILED(hr))
            return 3;
        auto desc = shared->GetDesc();
        if (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM || desc.Width < 320 || desc.Height < 320)
            return 4;
        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type = D3D12_COMMAND_LIST_TYPE_COPY;
        ComPtr<ID3D12CommandQueue> q;
        CHECK(b->CreateCommandQueue(&qd, IID_PPV_ARGS(&q)))
        ComPtr<ID3D12CommandAllocator> alloc;
        CHECK(b->CreateCommandAllocator(qd.Type, IID_PPV_ARGS(&alloc)))
        ComPtr<ID3D12GraphicsCommandList> cmd;
        CHECK(b->CreateCommandList(0, qd.Type, alloc.Get(), nullptr, IID_PPV_ARGS(&cmd)))
        ComPtr<ID3D12Fence> fence;
        CHECK(b->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = 409600;
        rd.Height = 1;
        rd.DepthOrArraySize = rd.MipLevels = 1;
        rd.SampleDesc.Count = 1;
        rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_READBACK;
        ComPtr<ID3D12Resource> dst;
        CHECK(b->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                         IID_PPV_ARGS(&dst)))
        D3D12_TEXTURE_COPY_LOCATION from{}, to{};
        from.pResource = shared.Get();
        to.pResource = dst.Get();
        to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        to.PlacedFootprint.Footprint = {desc.Format, 320, 320, 1, 1280};
        UINT x = UINT(desc.Width / 2) - 160, y = desc.Height / 2 - 160;
        D3D12_BOX crop{x, y, 0, x + 320, y + 320, 1};
        cmd->CopyTextureRegion(&to, 0, 0, 0, &from, &crop);
        CHECK(cmd->Close())
        ID3D12CommandList *lists[] = {cmd.Get()};
        q->ExecuteCommandLists(1, lists);
        CHECK(q->Signal(fence.Get(), 1))
        HANDLE ev = CreateEvent(nullptr, FALSE, FALSE, nullptr);
        if (!ev)
            return 5;
        HRESULT armed = fence->SetEventOnCompletion(1, ev);
        if (FAILED(armed))
        {
            CloseHandle(ev);
            CHECK(armed)
        }
        DWORD wait = WaitForSingleObject(ev, 3000);
        CloseHandle(ev);
        printf("copy wait=%u fence=%llu removed=%08X\n", unsigned(wait), fence->GetCompletedValue(),
               unsigned(b->GetDeviceRemovedReason()));
        if (wait != WAIT_OBJECT_0 || fence->GetCompletedValue() != 1 || FAILED(b->GetDeviceRemovedReason()))
            return 6;
    }
    ComPtr<ID3D12Resource> native;
    printf("direct12=%08X\n", unsigned(frame.As(&native)));
    t.Reset();
    frame.Reset();
    v.Reset();
    guard.owner = nullptr;
    CHECK(dup->ReleaseFrame()) return 0;
}

int main()
{
    ComPtr<IDXGIFactory1> f;
    CHECK(CreateDXGIFactory1(IID_PPV_ARGS(&f)))
    for (UINT i = 0;; ++i)
    {
        ComPtr<IDXGIAdapter1> a;
        if (f->EnumAdapters1(i, &a) != S_OK)
            break;
        for (UINT j = 0;; ++j)
        {
            ComPtr<IDXGIOutput> o;
            if (a->EnumOutputs(j, &o) != S_OK)
                break;
            DXGI_OUTPUT_DESC d{};
            CHECK(o->GetDesc(&d))
            if (!d.AttachedToDesktop)
                continue;
            printf("adapter=%u output=%u primary=%d ", i, j,
                   d.DesktopCoordinates.left == 0 && d.DesktopCoordinates.top == 0);
            if (d.DesktopCoordinates.left == 0 && d.DesktopCoordinates.top == 0)
                return probe(a.Get(), j);
        }
    }
    return 7;
}

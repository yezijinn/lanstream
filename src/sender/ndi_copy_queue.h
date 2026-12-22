#pragma once
#include <cstring>
#include "../common/shared_surface.h"
#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_2.h>
#include <memory>
#include <wrl/client.h>
#pragma comment(lib, "d3d12.lib")

namespace ether_stream
{
inline HRESULT awaitCopy(ID3D12Fence *fence, UINT64 value)
{
    if (!value) return S_OK;
    if (fence->GetCompletedValue() < value) {
        const HRESULT hr = fence->SetEventOnCompletion(value, nullptr);
        if (FAILED(hr)) return hr;
    }
    const auto completed = fence->GetCompletedValue();
    return completed >= value && completed != UINT64_MAX ? S_OK : DXGI_ERROR_DEVICE_REMOVED;
}

struct NdiSlot
{
    Microsoft::WRL::ComPtr<ID3D12Resource> heap;
    uint8_t *pixels = nullptr;
    UINT pitch = 0;
    UINT64 tickHz = 0, tickOffset = 0;
    // Query data shares the slot lifetime. Only read after the copy fence.
    bool readTiming(UINT64 (&values)[2]) const noexcept
    {
        if (!tickHz) return false;
        std::memcpy(values, pixels + tickOffset, sizeof values);
        return values[1] >= values[0];
    }
    Microsoft::WRL::ComPtr<ID3D12Fence> fence;
    UINT64 ticket = 0;
    HRESULT wait() const { return awaitCopy(fence.Get(), ticket); }
    ~NdiSlot()
    {
        if (pixels)
        {
            D3D12_RANGE none{};
            heap->Unmap(0, &none);
        }
    }
};

// Single producer. Queued tasks retain their slot through the synchronous SDK call.
class NdiCopyQueue
{
    template <class T> using Ptr = Microsoft::WRL::ComPtr<T>;
    Ptr<ID3D12Device> device_;
    Ptr<ID3D12CommandQueue> queue_;
    Ptr<ID3D12CommandAllocator> allocator_;
    Ptr<ID3D12QueryHeap> timestamps_;
    Ptr<ID3D12GraphicsCommandList> commands_[4];
    UINT width_ = 0, height_ = 0;
    Ptr<ID3D12Fence> fence_;
    Ptr<ID3D11DeviceContext4> producer_;
    Ptr<ID3D11Fence> ready11_;
    Ptr<ID3D12Fence> ready12_;
    UINT64 serial_ = 0;
    Ptr<ID3D11Texture2D> crop11_;
    Ptr<ID3D12Resource> crop12_;
    bool verify_ = true;
    std::shared_ptr<NdiSlot> slots_[4];
    unsigned count_ = 3;

  public:
    // The last queued task may have been discarded without any consumer.
    ~NdiCopyQueue() { awaitCopy(fence_.Get(),serial_); }
    bool clockPair(UINT64& gpu, UINT64& cpu) const noexcept {
        return timestamps_ && queue_ && SUCCEEDED(queue_->GetClockCalibration(&gpu,&cpu));
    }
    void resetSources()
    {
        verify_ = true;
    }
    HRESULT init(IDXGIAdapter *adapter, ID3D11DeviceContext *context, UINT width, UINT height, bool traceGpu,
                 surface::Reader* sharedFrame=nullptr, DWORD pid=0, HWND target=nullptr, bool retainPrevious=false)
    {
#define NDI_CHECK(expr)                                                                                                \
    do                                                                                                                 \
    {                                                                                                                  \
        const HRESULT result_ = (expr);                                                                                \
        if (FAILED(result_))                                                                                           \
            return result_;                                                                                            \
    } while (false)
        // Per-encoder reuse pins one completed slot. Keep the original three
        // producer/queue/consumer slots available even when encoding stalls.
        count_ = retainPrevious ? 4u : 3u;
        NDI_CHECK(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device_)));
        Ptr<ID3D11Device5> producerDevice;
        if (sharedFrame) {
            NDI_CHECK(sharedFrame->start(device_.Get(),pid,target,width));
            crop12_=sharedFrame->texture();
        } else {
            NDI_CHECK(context->QueryInterface(IID_PPV_ARGS(&producer_)));
            Ptr<ID3D11Device> d11;
            context->GetDevice(&d11);
            NDI_CHECK(d11.As(&producerDevice));
            NDI_CHECK(device_->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&ready12_)));
            HANDLE shared = nullptr;
            NDI_CHECK(device_->CreateSharedHandle(ready12_.Get(), nullptr, GENERIC_ALL, nullptr, &shared));
            const HRESULT imported = producerDevice->OpenSharedFence(shared, IID_PPV_ARGS(&ready11_));
            CloseHandle(shared);
            NDI_CHECK(imported);
        }
        D3D12_COMMAND_QUEUE_DESC desc{};
        desc.Type = D3D12_COMMAND_LIST_TYPE_COPY;
        NDI_CHECK(device_->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue_)));
        NDI_CHECK(device_->CreateCommandAllocator(desc.Type, IID_PPV_ARGS(&allocator_)));
        width_ = width;
        height_ = height;
        NDI_CHECK(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)));
        UINT64 tickHz = 0;
        if (traceGpu)
        {
            D3D12_FEATURE_DATA_D3D12_OPTIONS3 caps{};
            D3D12_QUERY_HEAP_DESC queries{};
            queries.Type = D3D12_QUERY_HEAP_TYPE_COPY_QUEUE_TIMESTAMP;
            queries.Count = 2 * count_;
            if (SUCCEEDED(device_->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS3, &caps, sizeof caps)) &&
                caps.CopyQueueTimestampQueriesSupported && SUCCEEDED(queue_->GetTimestampFrequency(&tickHz)) &&
                tickHz && FAILED(device_->CreateQueryHeap(&queries, IID_PPV_ARGS(&timestamps_))))
                timestamps_.Reset();
        }
        const UINT pitch = (4u * width + 255u) & ~255u;
        D3D12_RESOURCE_DESC buf{};
        buf.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        const UINT64 pixelBytes = UINT64(pitch) * height;
        buf.Width = pixelBytes + (timestamps_ ? 2 * sizeof(UINT64) : 0);
        buf.Height = 1;
        buf.DepthOrArraySize = buf.MipLevels = 1;
        buf.SampleDesc.Count = 1;
        buf.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_READBACK;
        if (!sharedFrame) {
            // Own the GPU crop. Never import a desktop surface that DXGI may rotate or update.
            auto image = buf;
            image.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            image.Width = width;
            image.Flags = D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS | D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
            image.Height = height;
            image.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            image.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
            D3D12_HEAP_PROPERTIES gpu{};
            gpu.Type = D3D12_HEAP_TYPE_DEFAULT;
            NDI_CHECK(device_->CreateCommittedResource(&gpu, D3D12_HEAP_FLAG_SHARED, &image, D3D12_RESOURCE_STATE_COMMON,
                                                       nullptr, IID_PPV_ARGS(&crop12_)));
            HANDLE surface = nullptr;
            NDI_CHECK(device_->CreateSharedHandle(crop12_.Get(), nullptr, GENERIC_ALL, nullptr, &surface));
            const HRESULT opened = producerDevice->OpenSharedResource1(surface, IID_PPV_ARGS(&crop11_));
            CloseHandle(surface);
            NDI_CHECK(opened);
        }
        // Both resources and the footprint stay fixed for this queue's lifetime.
        // Record one closed list per slot on a shared, never-reset allocator.
        for (unsigned i = 0; i < count_; ++i)
        {
            auto &slot = slots_[i];
            slot = std::make_shared<NdiSlot>();
            slot->pitch = pitch;
            slot->fence = fence_;
            NDI_CHECK(device_->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &buf, D3D12_RESOURCE_STATE_COPY_DEST,
                                                       nullptr, IID_PPV_ARGS(&slot->heap)));
            NDI_CHECK(slot->heap->Map(0, nullptr, reinterpret_cast<void **>(&slot->pixels)));
            auto &list = commands_[i];
            NDI_CHECK(device_->CreateCommandList(0, desc.Type, allocator_.Get(), nullptr, IID_PPV_ARGS(&list)));
            D3D12_TEXTURE_COPY_LOCATION from{}, to{};
            from.pResource = crop12_.Get();
            to.pResource = slot->heap.Get();
            to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            to.PlacedFootprint.Footprint = {DXGI_FORMAT_B8G8R8A8_UNORM, width, height, 1, pitch};
            if (timestamps_) list->EndQuery(timestamps_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2*i);
            list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
            if (timestamps_)
            {
                list->EndQuery(timestamps_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2*i+1);
                list->ResolveQueryData(timestamps_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2*i, 2,
                                       slot->heap.Get(), pixelBytes);
                slot->tickOffset = pixelBytes;
                slot->tickHz = tickHz;
            }
            NDI_CHECK(list->Close());
        }
        return S_OK;
    }
    // A shared crop can only be reused after the GPU has consumed it.
    HRESULT finishRead() const { return awaitCopy(fence_.Get(),serial_); }
    HRESULT read(ID3D11Texture2D *texture, const D3D11_TEXTURE2D_DESC &input, const D3D11_BOX &area, std::shared_ptr<NdiSlot> &output, bool &fresh, bool overlap, surface::Reader* sharedFrame=nullptr)
    {
        // Only one GPU copy is in flight. Do not overwrite the crop or replay
        // a list until the previous reader has retired.
        NDI_CHECK(awaitCopy(fence_.Get(),serial_));
        fresh = verify_ && !sharedFrame;
        verify_ = false;
        if (input.Format != DXGI_FORMAT_B8G8R8A8_UNORM || input.SampleDesc.Count != 1)
            return DXGI_ERROR_UNSUPPORTED;
        // A reference cannot be reacquired by a consumer once only the pool holds it.
        if (area.right - area.left != width_ || area.bottom - area.top != height_)
            return E_INVALIDARG;
        unsigned index = 0;
        for (; index < count_; ++index)
            if (slots_[index].use_count() == 1)
            {
                output = slots_[index];
                break;
            }
        if (index == count_)
            return E_PENDING;
        if (sharedFrame) {
            NDI_CHECK(sharedFrame->orderCopy(queue_.Get()));
        } else {
            // AcquireNextFrame orders the D3D11 context, not our independent copy queue.
            // The cross-API fence still orders every replay after its crop.
            producer_->CopySubresourceRegion(crop11_.Get(), 0, 0, 0, 0, texture, 0, &area);
            NDI_CHECK(producer_->Signal(ready11_.Get(), serial_ + 1));
            producer_->Flush();
        }
        ID3D12CommandList *lists[] = {commands_[index].Get()};
        if (!sharedFrame) NDI_CHECK(queue_->Wait(ready12_.Get(), serial_ + 1));
        queue_->ExecuteCommandLists(1, lists);
        NDI_CHECK(queue_->Signal(fence_.Get(), serial_ + 1));
        output->ticket = ++serial_;
        return overlap && !fresh ? S_OK : output->wait();
#undef NDI_CHECK
    }
};
} // namespace ether_stream

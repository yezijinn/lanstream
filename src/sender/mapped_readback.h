#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <d3d11.h>
#include <wrl/client.h>

namespace ether_stream {
// One producer, one queued frame and one encoder. In particular, a replaced
// frame can return its lease without ever reaching the encoder. Only the
// producer touches the immediate context until both workers have joined.
class MappedReadback {
  public:
    struct Surface {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> image;
        const uint8_t* bytes = nullptr;
        std::atomic<bool> busy{false};
    };
    struct Release {
        void operator()(Surface* surface) const noexcept {
            surface->busy.store(false, std::memory_order_release);
        }
    };
    using Lease = std::unique_ptr<Surface, Release>;

    MappedReadback() = default;
    MappedReadback(const MappedReadback&) = delete;
    MappedReadback& operator=(const MappedReadback&) = delete;
    ~MappedReadback() {
        for (auto& slot : slots_) unmap(slot);
    }
    HRESULT init(ID3D11Device* device, ID3D11DeviceContext* context, const D3D11_TEXTURE2D_DESC& desc) {
        if (!device || !context || context_ || desc.Usage != D3D11_USAGE_STAGING ||
            desc.CPUAccessFlags != D3D11_CPU_ACCESS_READ || desc.MipLevels != 1 ||
            desc.ArraySize != 1 || desc.SampleDesc.Count != 1) return E_INVALIDARG;
        context_ = context;
        for (auto& slot : slots_) {
            const HRESULT hr = device->CreateTexture2D(&desc, nullptr, &slot.image);
            if (FAILED(hr)) return hr;
        }
        initialized_ = true;
        return S_OK;
    }

    // No lease holder may access a returned slot. Only this producer
    // acquires a slot or touches the immediate D3D11 context.
    void reclaim() noexcept {
        for (auto& slot : slots_)
            if (!slot.busy.load(std::memory_order_acquire)) unmap(slot);
    }

    Lease acquire(bool overlap = false) noexcept {
        if (!initialized_) return {};
        if (overlap) {
            // Keep driver calls out of the path to CopySubresourceRegion.
            for (auto& slot : slots_) {
                if (slot.busy.load(std::memory_order_acquire) || slot.bytes) continue;
                slot.busy.store(true, std::memory_order_relaxed);
                return Lease(&slot);
            }
        }
        // There is only one acquirer. Re-use a warm surface immediately
        // unless the queue or the encoder still has a reference to it.
        for (auto& slot : slots_) {
            if (slot.busy.load(std::memory_order_acquire)) continue;
            slot.busy.store(true, std::memory_order_relaxed);
            unmap(slot);
            return Lease(&slot);
        }
        return {};
    }
  private:
    void unmap(Surface& surface) noexcept {
        if (surface.bytes) {
            context_->Unmap(surface.image.Get(), 0);
            surface.bytes = nullptr;
        }
    }
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    Surface slots_[3];
    bool initialized_ = false;
};
} // namespace ether_stream

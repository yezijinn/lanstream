#pragma once
#include <d3d11_4.h>
#include <wrl/client.h>

namespace ether_stream {
// A single immediate-context owner, with at most one outstanding event.
// A timeout permanently retires this event. A late driver notification
// must never count as completion of a different copy. Map is authoritative.
class ReadbackEvent {
    Microsoft::WRL::ComPtr<ID3D11DeviceContext3> context_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext4> queue_;
    Microsoft::WRL::ComPtr<ID3D11Fence> fence_;
    UINT64 ticket_ = 0;
    HANDLE signal_ = nullptr;
    enum class State { New, Idle, Pending, Retired };
    State state_ = State::New;
  public:
    ReadbackEvent() = default;
    ReadbackEvent(const ReadbackEvent&) = delete;
    ReadbackEvent& operator=(const ReadbackEvent&) = delete;
    ~ReadbackEvent() { if (signal_) CloseHandle(signal_); }

    bool init(ID3D11DeviceContext* context, bool useFence=false) noexcept {
        if (!context || state_ != State::New || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
            return false;
        if (FAILED(context->QueryInterface(IID_PPV_ARGS(&context_)))) return false;
        if (useFence) {
            Microsoft::WRL::ComPtr<ID3D11Device> device;
            Microsoft::WRL::ComPtr<ID3D11Device5> device5;
            context->GetDevice(device.GetAddressOf());
            if (!device || FAILED(device.As(&device5)) || FAILED(context_.As(&queue_)) ||
                FAILED(device5->CreateFence(0,D3D11_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence_)))) return false;
        }
        signal_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!signal_) return false;
        state_ = State::Idle;
        return true;
    }
    bool active() const noexcept { return state_ == State::Idle; }
    bool submit() noexcept {
        if (state_ != State::Idle) return false;
        state_ = State::Pending;
        if (fence_) {
            // Place this ticket immediately after the crop. No global fence
            // or CPU polling. A failed signal still needs an ordinary Flush.
            if (FAILED(queue_->Signal(fence_.Get(), ++ticket_))) {
                state_ = State::Retired;
                return false;
            }
            queue_->Flush();
        } else {
            context_->Flush1(D3D11_CONTEXT_TYPE_ALL, signal_);
        }
        return true;
    }
    bool complete() noexcept {
        if (state_ != State::Pending) return false;
        // Bound only the optional wait. Ordinary Map must still succeed.
        bool done = false;
        if (fence_) {
            auto value = fence_->GetCompletedValue();
            if (value < ticket_ && SUCCEEDED(fence_->SetEventOnCompletion(ticket_,signal_)) &&
                WaitForSingleObject(signal_,8) == WAIT_OBJECT_0)
                value = fence_->GetCompletedValue();
            done = value == ticket_;
        } else {
            done = WaitForSingleObject(signal_, 8) == WAIT_OBJECT_0;
        }
        state_ = done ? State::Idle : State::Retired;
        return done;
    }
};
} // namespace ether_stream

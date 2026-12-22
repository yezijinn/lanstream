#pragma once
#include <cstdint>

namespace ether_stream {
// Capture-thread local. Only used for opt-in NDI polling. A blocking Map
// still consumes this frame, so backing off cannot discard stale/new frames.
class NdiReadbackPolicy {
public:
    static constexpr std::uint64_t budgetUs = 500;
    bool shouldPoll() const noexcept { return !blocked_ || remaining_ == 0; }

    // Observe successful Maps only. Poll misses are measured from the
    // HRESULT, not from wall time (a preemption alone isn't a missed poll).
    void observe(bool pollHit, std::uint64_t mapUs) noexcept {
        if (!blocked_) {
            if (pollHit) {
                if (debt_) --debt_;
            } else if (++debt_ >= 4) {
                blocked_ = true;
                remaining_ = 15;
            }
            return;
        }
        const bool probe = remaining_ == 0;
        if (probe) remaining_ = 15;
        else --remaining_;
        // A slow blocking wake can hide an idle GPU. Probe once every
        // 16 frames, or recover earlier on three cheap blocking reads.
        quick_ = (!probe && mapUs < 350) ? quick_ + 1 : 0;
        if (pollHit || quick_ >= 3) *this = {};
    }
private:
    unsigned debt_ = 0, remaining_ = 0, quick_ = 0;
    bool blocked_ = false;
};
}

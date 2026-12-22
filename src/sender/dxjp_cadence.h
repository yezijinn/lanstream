#pragma once
#include <cstdint>

namespace ether_stream {
// For an explicit rate below the display refresh. Charge only for an actual
// image. Keep the credit bounded *without* resetting it to zero on overflow.
// Measured in millionths of an image, so a fractional period never drifts.
class DxjpCadence {
    static constexpr int64_t unit = 1000000;
    int64_t credit_ = 0;
    uint64_t last_ = 0;
    unsigned rate_ = 0;
public:
    void reset() noexcept { rate_ = 0; }
    bool take(uint64_t us, unsigned fps) noexcept {
        if (!fps || fps > 1000) { reset(); return true; }
        const auto gap = us - last_;
        if (rate_ != fps || us < last_ || gap >= 40000 || gap * fps >= 6 * unit) {
            credit_ = unit; // first real image after idle is immediately eligible
        } else {
            credit_ += static_cast<int64_t>(gap * fps);
            if (credit_ > 6 * unit) credit_ = 6 * unit;
        }
        last_ = us;
        rate_ = fps;
        if (credit_ < unit * 3 / 4) return false;
        credit_ -= unit;
        return true;
    }
};
} // namespace ether_stream

#pragma once
#include <cstdint>
#include <cstring>
#include <memory>
#include <utility>

namespace ether_stream {
// One encoder, fixed crop, sampling, restart interval and quality for the entire session.
// The compressor owns the previous bitstream until the next call to compress().
// Retain a completed readback slot, never a pointer to an unowned or mapped staging texture.
template<class Slot>
class JpegRepeat {
    std::shared_ptr<Slot> last_;
    unsigned long bytes_ = 0;
    unsigned side_ = 0;
    uint64_t ticket_ = 0;

public:
    // Consume the entry even on mismatch or failure. No stale output can survive
    // an encoder error, a fallback to staging, a size change or a quality retry.
    unsigned long consume(const std::shared_ptr<Slot>& next, unsigned side) noexcept {
        auto prev = std::move(last_);
        if (!prev || !next || next == prev || !side || side != side_ || side > 512) return 0;
        if (!ticket_ || prev->ticket != ticket_ || !next->ticket) return 0;
        const size_t rowBytes = size_t(side) * 4;
        if (prev->pitch < rowBytes || next->pitch < rowBytes) return 0;
        auto a = prev->pixels;
        auto b = next->pixels;
        const size_t mid = side / 2;
        // Cheap rejection for motion even when the outer region is black.
        if (std::memcmp(a + mid * prev->pitch + mid * 4, b + mid * next->pitch + mid * 4, 4)) return 0;
        if (prev->pitch == rowBytes && next->pitch == rowBytes)
            return std::memcmp(a, b, rowBytes * side) ? 0 : bytes_;
        for (size_t y=0; y<side; ++y)
            if (std::memcmp(a + y * prev->pitch, b + y * next->pitch, rowBytes)) return 0;
        return bytes_;
    }
    void remember(const std::shared_ptr<Slot>& current, unsigned side, unsigned long bytes) noexcept {
        last_ = current;
        ticket_ = current ? current->ticket : 0;
        bytes_ = bytes;
        side_ = side;
    }
};
} // namespace ether_stream

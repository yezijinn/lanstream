#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace ether_stream {
// Caller serializes accesses. These are reusable CPU buffers, never extra
// queued frames. Keep at most two and cap the additional DXJP storage.
class ReadbackCache {
    using Buffer = std::vector<uint8_t>;
    Buffer next_, spare_;
    bool awaitingReturn_ = false;
    static constexpr size_t limit = 2u*1024u*1024u;
public:
    uint64_t hitsFromSpare = 0;
    uint64_t growth = 0;

    void warm(size_t bytes) {
        if (!bytes || bytes > limit) return;
        next_.resize(bytes);
        spare_.resize(bytes);
    }

    void give(Buffer& buf, bool ndi, bool dxjp) noexcept {
        if (buf.empty() || buf.capacity()<64u*1024u) return;
        awaitingReturn_ = false;
        if (buf.capacity()>next_.capacity()) next_.swap(buf);
        if ((ndi || (dxjp && buf.capacity()<=limit)) && buf.capacity()>spare_.capacity())
            spare_.swap(buf);
    }

    // Called with the empty destination of a new task, before Map.
    void take(Buffer& buf) noexcept {
        if (!next_.empty()) {
            next_.swap(buf);
            if (awaitingReturn_) ++hitsFromSpare;
        }
        awaitingReturn_ = true;
        if (!spare_.empty()) next_.swap(spare_);
    }
};
} // namespace ether_stream

#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace ether_stream {
// UDP_SEND_MSG_SIZE splits one send into fixed-length datagrams. Each segment
// keeps its original DXJP header. Only the final segment may be shorter.
struct DxjpBatch {
    static constexpr size_t header = 48, limit = 8;
    std::array<unsigned char, limit * (header + 1400)> data;
    struct Block { size_t wire, payload; uint32_t parts; };
    Block pack(const unsigned char* base, const unsigned char* jpeg, size_t size,
               size_t offset, size_t chunk) noexcept {
        if (!base || !jpeg || size > UINT32_MAX || offset >= size ||
            (chunk != 1200 && chunk != 1400) || offset % chunk) return {};
        Block r{};
        while (r.parts < limit && offset < size) {
            auto p = data.data() + r.wire;
            const auto len = (std::min)(chunk, size - offset);
            std::memcpy(p,base,header);
            const auto put = [p](int i,size_t x) {
                for(int b=3;b>=0;--b) {
                    p[i+b]=static_cast<unsigned char>(x);
                    x>>=8;
                }
            };
            put(12,offset/chunk);
            put(24,offset);
            put(28,len);
            std::memcpy(p+header,jpeg+offset,len);
            r.wire+=header+len;
            r.payload+=len;
            ++r.parts;
            offset+=len;
        }
        return r;
    }
};
}

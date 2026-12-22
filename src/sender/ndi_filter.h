#pragma once
#include <cstdint>
#include <cstring>
#include <emmintrin.h>

namespace ether_stream {
// BGRX only. The 1:2:1 horizontal filter is bounded to +/-4 per BGR
// component. Keep X and the outer blocks intact. No cross-row loads.
// Separate output keeps the DXGI samples used for trace matching intact.
inline void filterNdiRow(const uint8_t* src, uint8_t* dst, size_t bytes) {
    if (bytes < 48) {
        std::memcpy(dst, src, bytes);
        return;
    }
    const auto limit = _mm_set1_epi32(0x00040404);
    const auto one = _mm_set1_epi8(1);
    std::memcpy(dst, src, 16);
    size_t x = 16;
    for (; x + 32 <= bytes; x += 16) {
        const auto read = [&](size_t offset) {
            return _mm_loadu_si128(reinterpret_cast<const __m128i*>(src+offset));
        };
        const auto center = read(x);
        const auto neighbors = _mm_avg_epu8(read(x-4), read(x+4));
        // Alternate tie direction using the center byte parity.
        const auto bias = _mm_and_si128(_mm_xor_si128(center,neighbors), _mm_and_si128(center,one));
        const auto smooth = _mm_sub_epi8(_mm_avg_epu8(center,neighbors),bias);
        const auto clipped = _mm_max_epu8(_mm_subs_epu8(center,limit),
                                          _mm_min_epu8(_mm_adds_epu8(center,limit),smooth));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst+x), clipped);
    }
    std::memcpy(dst+x, src+x, bytes-x);
}
// One load per four BGRX pixels. Pair horizontal neighbors, round to
// nearest even, preserve X and cap the change of each color component.
inline void pairNdiRow(const uint8_t* src, uint8_t* dst, size_t bytes) {
    const auto limit = _mm_set1_epi32(0x00040404);
    const auto one = _mm_set1_epi8(1);
    size_t x = 0;
    for (; x + 16 <= bytes; x += 16) {
        const auto a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src+x));
        const auto b = _mm_shuffle_epi32(a, _MM_SHUFFLE(2,3,0,1));
        const auto avg = _mm_avg_epu8(a,b);
        const auto bias = _mm_and_si128(_mm_xor_si128(a,b), _mm_and_si128(avg,one));
        const auto v = _mm_sub_epi8(avg,bias);
        const auto out = _mm_max_epu8(_mm_subs_epu8(a,limit),
                                      _mm_min_epu8(_mm_adds_epu8(a,limit),v));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst+x),out);
    }
    if (x < bytes) std::memcpy(dst+x,src+x,bytes-x);
}
} // namespace ether_stream

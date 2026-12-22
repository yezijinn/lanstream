#pragma once
#include <cstddef>
#include <cstring>
#include <emmintrin.h>

namespace ether_stream {
// Read-only DXGI staging memory -> ordinary CPU memory. Cached stores
// keep the bytes available to the SDK, which reads them immediately.
inline void copyNdiSurface(void* output, const void* input, std::size_t bytes) noexcept {
    auto* dst = static_cast<unsigned char*>(output);
    const auto* src = static_cast<const unsigned char*>(input);
    constexpr std::size_t ahead = 4096;
    constexpr std::size_t block = 128;
    std::size_t offset = 0;
    for (; bytes - offset >= ahead + block; offset += block) {
        const auto* next = reinterpret_cast<const char*>(src + offset + ahead);
        _mm_prefetch(next, _MM_HINT_T0);
        _mm_prefetch(next + 64, _MM_HINT_T0);
        for (std::size_t j = 0; j < block; j += 16) {
            const auto v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + offset + j));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + offset + j), v);
        }
    }
    // Includes all short copies and any unaligned tail.
    if (offset != bytes) std::memcpy(dst + offset, src + offset, bytes - offset);
}
}

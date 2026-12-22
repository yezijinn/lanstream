#pragma once
#include "ndi_filter.h"
#include <immintrin.h>

namespace ether_stream {
// Call only after OS AVX2 support has been checked. Keep the rest of
// the executable at its baseline ISA, including the SSE2 fallback.
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable: 4752)
__declspec(noinline)
#else
__attribute__((target("avx2"),noinline))
#endif
inline void pairNdiAvx2(const uint8_t* src, uint8_t* dst, size_t bytes) {
    const auto limit = _mm256_set1_epi32(0x00040404);
    const auto one = _mm256_set1_epi8(1);
    size_t x = 0;
    // Each cache line is independent. Avoid non-temporal stores because
    // the synchronous encoder reads dst immediately.
    for (; bytes - x >= 64; x += 64) {
        if (bytes - x >= 4160)
            _mm_prefetch(reinterpret_cast<const char*>(src + x + 4096), _MM_HINT_T0);
        for (size_t k = 0; k < 64; k += 32) {
            const auto a = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(src+x+k));
            const auto b = _mm256_shuffle_epi32(a, _MM_SHUFFLE(2,3,0,1));
            const auto avg = _mm256_avg_epu8(a,b);
            const auto bias = _mm256_and_si256(_mm256_xor_si256(a,b),_mm256_and_si256(avg,one));
            const auto v = _mm256_sub_epi8(avg,bias);
            const auto out = _mm256_max_epu8(_mm256_subs_epu8(a,limit),
                                             _mm256_min_epu8(_mm256_adds_epu8(a,limit),v));
            _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst+x+k),out);
        }
    }
    _mm256_zeroupper();
    if (x < bytes) pairNdiRow(src+x,dst+x,bytes-x);
}
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
}

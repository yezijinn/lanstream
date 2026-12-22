#pragma once
#include <cstdint>
#include <immintrin.h>

namespace ether_stream {
// Packed SD 4:2:2, limited range BT.601. The receiver switches matrices for HD.
// Callers validate AVX2 support, width % 16 == 0, even height and BGRA pitch.
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable:4752)
#endif
inline __m256i ndiPack16(const uint8_t* p) {
    const auto a = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p));
    const auto b = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p+32));
    const auto dot = [a,b](int weights) {
        const auto w = _mm256_set1_epi32(weights);
        return _mm256_hadd_epi16(_mm256_maddubs_epi16(a,w), _mm256_maddubs_epi16(b,w));
    };
    // Apply unsigned Y weights to signed (pixel - 128), then undo the bias.
    // Both maddubs pairs and their sum fit int16. The final Y is unsigned.
    const auto weights = _mm256_set1_epi32(0x00428119);
    const auto sign = _mm256_set1_epi8(-128);
    const auto ya = _mm256_maddubs_epi16(weights,_mm256_xor_si256(a,sign));
    const auto yb = _mm256_maddubs_epi16(weights,_mm256_xor_si256(b,sign));
    const auto y = _mm256_add_epi16(_mm256_hadd_epi16(ya,yb),
                                    _mm256_set1_epi16(16*256+128+220*128));
    const auto chroma = [](__m256i c) {
        const auto sum = _mm256_madd_epi16(c,_mm256_set1_epi16(1));
        return _mm256_srli_epi32(_mm256_add_epi32(sum,_mm256_set1_epi32(128*512+256)),9);
    };
    const auto u = chroma(dot(0x00DAB670)); // 112 B - 74 G - 38 R
    const auto v = chroma(dot(0x0070A2EE)); // -18 B - 94 G +112 R
    const auto uv = _mm256_or_si256(u,_mm256_slli_epi32(v,16));
    const auto packed = _mm256_or_si256(uv,_mm256_andnot_si256(_mm256_set1_epi16(255),y));
    return _mm256_permute4x64_epi64(packed,_MM_SHUFFLE(3,1,2,0));
}

template<bool soften>
__declspec(noinline) inline void packNdiUyvy(const uint8_t* src, int pitch, uint8_t* dst, int w, int h) {
    for (int y=0; y<h; y+=2) {
        for (int x=0; x<w; x+=16) {
            if (y+5<h) {
                _mm_prefetch(reinterpret_cast<const char*>(src+4*pitch+4*x),_MM_HINT_T0);
                _mm_prefetch(reinterpret_cast<const char*>(src+5*pitch+4*x),_MM_HINT_T0);
            }
            auto a = ndiPack16(src+4*x);
            auto b = ndiPack16(src+pitch+4*x);
            if constexpr (soften) {
                // Clip each Y change to eight levels. A zero limit on UV leaves
                // chroma untouched. No second image pass or temporary plane.
                const auto sums = _mm256_add_epi16(_mm256_srli_epi16(a,8),_mm256_srli_epi16(b,8));
                const auto blocks = _mm256_madd_epi16(sums,_mm256_set1_epi16(1));
                const auto mean = _mm256_srli_epi32(_mm256_add_epi32(blocks,_mm256_set1_epi32(2)),2);
                const auto yy = _mm256_or_si256(_mm256_slli_epi32(mean,8),_mm256_slli_epi32(mean,24));
                const auto clip = [yy](__m256i c) {
                    const auto limit = _mm256_set1_epi16(8*256);
                    return _mm256_max_epu8(_mm256_subs_epu8(c,limit),
                                            _mm256_min_epu8(_mm256_adds_epu8(c,limit),yy));
                };
                a=clip(a);
                b=clip(b);
            }
            _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst+2*x),a);
            _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst+2*w+2*x),b);
        }
        src+=2*pitch;
        dst+=4*w;
    }
    _mm256_zeroupper();
}
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
}

#define NOMINMAX
#include <windows.h>
#include "../src/sender/ndi_pair_avx2.h"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <random>
#include <vector>

int main() {
    std::mt19937 rng(37);
    for (int width : {1, 3, 4, 8, 11, 12, 13, 15, 16, 31, 32, 319, 320, 321, 4096}) {
        const size_t bytes = static_cast<size_t>(width) * 4;
        std::vector<uint8_t> src(bytes + 17), dst(bytes + 23, 0xab);
        for (int iteration = 0; iteration < 64; ++iteration) {
            for (auto& v : src) v = static_cast<uint8_t>(rng());
            const auto original = src;
            const auto* row = src.data() + 3;
            ether_stream::filterNdiRow(row, dst.data()+5, bytes);
            assert(src == original);
            for (size_t j=0; j<dst.size(); ++j) {
                if (j<5 || j>=bytes+5) {
                    assert(dst[j]==0xab);
                    continue;
                }
                const size_t i=j-5;
                const int c=row[i];
                int expected=c;
                if (i>=16 && (i/16)*16+32<=bytes && i%4!=3) {
                    const int neighbor=(row[i-4]+row[i+4]+1)/2;
                    const int value=(c+neighbor+1)/2-((c^neighbor)&c&1);
                    expected=std::clamp(value,c-4,c+4);
                }
                assert(dst[j]==expected);
            }
            ether_stream::pairNdiRow(row, dst.data()+5, bytes);
            if (IsProcessorFeaturePresent(PF_AVX2_INSTRUCTIONS_AVAILABLE)) {
                std::vector<uint8_t> actual(bytes+23,0xab);
                ether_stream::pairNdiAvx2(row,actual.data()+5,bytes);
                assert(actual==dst);
            }
            assert(src == original);
            for (size_t j=0; j<dst.size(); ++j) {
                if (j<5 || j>=bytes+5) {
                    assert(dst[j]==0xab);
                    continue;
                }
                const size_t i=j-5;
                const int c=row[i];
                int expected=c;
                if (i < bytes/16*16 && i%4!=3) {
                    const int sum=c+row[i^4];
                    const int rounded=sum/2+int(sum%4==3);
                    expected=std::clamp(rounded,c-4,c+4);
                }
                assert(dst[j]==expected);
            }
        }
    }
    std::puts("960 NDI filter rows passed");
}

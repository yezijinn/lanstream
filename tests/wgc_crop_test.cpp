#include "../src/sender/wgc_crop.h"
#include <cassert>
#include <cstdio>
using ether_stream::captureAxis;
static_assert(captureAxis(2560, 320).extent == 1440);
static_assert(captureAxis(1440, 320).extent == 880);
static_assert(captureAxis(321, 320).offset == 0);
int main() {
    unsigned checks = 0;
    for (unsigned source = 1; source <= 8192; ++source) {
        assert(captureAxis(source, 0).extent == source);
        for (unsigned crop = 1; crop <= 2048; ++crop) {
            const auto axis = captureAxis(source, crop);
            const auto copy = source < crop ? source : crop;
            assert(axis.extent <= source && axis.offset + copy == axis.extent);
            assert(axis.offset == (source - copy) / 2);
            assert((axis.extent < crop ? axis.extent : crop) == copy);
            ++checks;
        }
    }
    std::printf("%u center crop checks passed\n", checks);
}

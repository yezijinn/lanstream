#include "../src/sender/ndi_copy.h"
#include <cassert>
#include <cstdint>
#include <random>
#include <vector>
int main() {
    std::mt19937 rng(61);
    for (size_t size : {0, 1, 15, 16, 127, 128, 129, 4095, 4096, 4223, 4224, 4225, 8192, 409600, 495616, 2073600}) {
        for (size_t misalign=0; misalign<16; ++misalign) {
            std::vector<uint8_t> src(size+misalign);
            for (auto& byte : src) byte = static_cast<uint8_t>(rng());
            auto original=src;
            const size_t offset = 32 - misalign;
            std::vector<uint8_t> output(size+48, 0xfe), expected(output);
            if (size) std::memcpy(expected.data()+offset, src.data()+misalign, size);
            ether_stream::copyNdiSurface(output.data()+offset, size ? src.data()+misalign : nullptr, size);
            assert(output==expected && original==src);
        }
    }
}

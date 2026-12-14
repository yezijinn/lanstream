#pragma once

namespace ether_stream {
inline constexpr int kMinimumJpegQuality = 70;

constexpr int jpegQuality(int value) {
    return value < kMinimumJpegQuality ? kMinimumJpegQuality : value > 100 ? 100 : value;
}
}

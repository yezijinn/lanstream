#pragma once

namespace ether_stream {
// WGC clips the right/bottom of a surface smaller than the source. Keep
// the original center, including the existing rounding for odd dimensions.
struct CaptureAxis {
    unsigned offset;
    unsigned extent;
};
constexpr CaptureAxis captureAxis(unsigned source, unsigned crop) noexcept {
    if (!crop || crop >= source) return {0, source};
    const unsigned start = (source - crop) / 2;
    return {start, start + crop};
}
}

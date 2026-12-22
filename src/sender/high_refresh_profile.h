#pragma once

namespace ether_stream {
// Restricted to the measured standard JPEG profiles. Explicit overrides
// bypass both defaults, including a request to disable just one of them.
constexpr bool preferMappedYield(bool fine, int crop, int fps, int quality,
                                 bool restart, bool detail, bool custom) noexcept {
    return fine && crop == 320 && (fps == 165 || fps == 240) &&
           quality == 88 && restart && !detail && !custom;
}
} // namespace ether_stream

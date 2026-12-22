#pragma once
#include <winsock2.h>
#include "dxjp_batch.h"

namespace ether_stream {
// A synchronous WSASend borrows the JPEG and these headers until it returns.
// Only the last segment may be short when UDP_SEND_MSG_SIZE is enabled.
struct DxjpVectors {
    static constexpr size_t capacity = DxjpBatch::limit;
    std::array<WSABUF, 2 * capacity> parts;

    DxjpVectors() = default;
    DxjpVectors(const DxjpVectors&) = delete;
    DxjpVectors& operator=(const DxjpVectors&) = delete;

    DxjpBatch::Block pack(const unsigned char* base, const unsigned char* jpeg,
                          size_t size, size_t offset, size_t chunk, size_t limit) noexcept {
        if (!base || !jpeg || size > UINT32_MAX || offset >= size ||
            (chunk != 1200 && chunk != 1400) || offset % chunk ||
            (limit != 2 && limit != 4 && limit != 8)) return {};
        DxjpBatch::Block block{};
        while (block.parts < limit && offset < size) {
            auto& head = headers_[block.parts];
            const size_t len = (std::min)(chunk, size - offset);
            std::memcpy(head.data(), base, head.size());
            const auto put = [&head](size_t pos, size_t value) {
                head[pos] = static_cast<unsigned char>(value >> 24);
                head[pos + 1] = static_cast<unsigned char>(value >> 16);
                head[pos + 2] = static_cast<unsigned char>(value >> 8);
                head[pos + 3] = static_cast<unsigned char>(value);
            };
            put(12, offset / chunk);
            put(24, offset);
            put(28, len);
            const auto index = 2 * block.parts;
            parts[index] = {static_cast<ULONG>(head.size()), reinterpret_cast<char*>(head.data())};
            // WSABUF is shared with receive APIs. WSASend only reads the buffer.
            parts[index + 1] = {static_cast<ULONG>(len),
                reinterpret_cast<char*>(const_cast<unsigned char*>(jpeg + offset))};
            block.wire += head.size() + len;
            block.payload += len;
            ++block.parts;
            offset += len;
        }
        return block;
    }
private:
    std::array<std::array<unsigned char, DxjpBatch::header>, capacity> headers_;
};
}

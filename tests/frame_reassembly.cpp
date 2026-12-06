#include "../src/receiver/frame_reassembly.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

using ether_stream::FrameHeader;
using ether_stream::kFrameMagic;

static void check(bool condition, const char* message) {
    if (condition) return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::exit(EXIT_FAILURE);
}

static const unsigned char kFirst[] = {1, 2, 3};
static const unsigned char kLast[] = {4, 5};
static const unsigned char kWhole[] = {1, 2, 3, 4, 5};

static FrameHeader first(uint32_t sequence) {
    return {kFrameMagic, sequence, 0, 2, 5, 3};
}

static FrameHeader last(uint32_t sequence) {
    return {kFrameMagic, sequence, 1, 2, 5, 2};
}

static void checkFrame(FrameReassembly::Result result) {
    check(result.data && result.size == sizeof(kWhole) && !result.error,
          "expected a complete 5-byte frame");
    check(std::memcmp(result.data, kWhole, sizeof(kWhole)) == 0,
          "reassembled bytes must be in fragment order");
}

int main() {
    FrameReassembly receiver;
    auto result = receiver.push(first(1), 10, kFirst, 0);
    check(!result.data && !result.error, "first fragment must stay pending");
    checkFrame(receiver.push(last(1), 10, kLast, 1));

    receiver.push(last(2), 10, kLast, 2);
    result = receiver.push(last(2), 10, kLast, 3);
    check(!result.data && !result.error, "a duplicate fragment must not complete a frame");
    checkFrame(receiver.push(first(2), 10, kFirst, 4));

    receiver.push(first(3), 10, kFirst, 5);
    result = receiver.push(last(3), 20, kLast, 6);
    check(!result.data && !result.error, "identical frame sequences from two sources must not mix");
    checkFrame(receiver.push(last(3), 10, kLast, 7));
    checkFrame(receiver.push(first(3), 20, kFirst, 8));

    FrameHeader wrongSize = last(4);
    wrongSize.payload_size = 1;
    receiver.push(first(4), 10, kFirst, 9);
    check(receiver.push(wrongSize, 10, kLast, 10).error, "reject an undersized combined frame");
    FrameHeader impossible = first(5);
    impossible.frame_size = 2;
    check(receiver.push(impossible, 10, kFirst, 11).error, "reject payload larger than its frame");
    wrongSize = last(6);
    wrongSize.frame_size = 6;
    receiver.push(first(6), 10, kFirst, 12);
    check(receiver.push(wrongSize, 10, kLast, 13).error, "reject conflicting frame metadata");

    receiver.push(first(7), 10, kFirst, 14);
    unsigned stale = 0;
    receiver.expire(14 + FrameReassembly::kTimeoutMs, [&](uint32_t sequence) {
        check(sequence == 7, "expire only the pending frame");
        ++stale;
    });
    check(stale == 1, "a pending frame must expire");
    check(!receiver.push(last(7), 10, kLast, 1015).data, "late fragment must not complete expired frame");
    checkFrame(receiver.push(first(7), 10, kFirst, 1016));

    // Age, not numeric sequence order, determines which frame to evict.
    receiver.push(first(UINT32_MAX), 10, kFirst, 2000);
    for (uint32_t seq = 0; seq < FrameReassembly::kMaxInflight - 1; ++seq) {
        check(!receiver.push(first(seq), 10, kFirst, 2001 + seq).evicted,
              "capacity must hold all pending frames");
    }
    result = receiver.push(first(1000), 10, kFirst, 2064);
    check(result.evicted, "a full queue must evict the oldest frame");
    checkFrame(receiver.push(last(0), 10, kLast, 2065));
    check(!receiver.push(last(UINT32_MAX), 10, kLast, 2066).data,
          "sequence wrap must not affect eviction order");

    std::puts("PASS: order, duplicates, source isolation, validation, expiry and eviction");
}

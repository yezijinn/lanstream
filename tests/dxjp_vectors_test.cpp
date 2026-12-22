// cl /std:c++17 /EHsc /MT /O2 /W4 /WX dxjp_vectors_test.cpp ws2_32.lib
#include "../src/sender/dxjp_vectors.h"
#include <ws2tcpip.h>
#include <cstdio>
#include <cstdlib>
#include <vector>

using ether_stream::DxjpBatch;
using ether_stream::DxjpVectors;

static void check(bool ok, const char* expression, int line) {
    if (ok) return;
    std::fprintf(stderr, "line %d: %s (WSA %d)\n", line, expression, WSAGetLastError());
    std::exit(1);
}
#define CHECK(expr) check((expr), #expr, __LINE__)

struct Socket {
    SOCKET value = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    Socket() { CHECK(value != INVALID_SOCKET); }
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    ~Socket() { closesocket(value); }
};

static void invalidInputs() {
    DxjpVectors vectors;
    unsigned char h[48]{}, p[1]{};
    const auto empty = [](DxjpBatch::Block b) {
        return !b.wire && !b.payload && !b.parts;
    };
    CHECK(empty(vectors.pack(nullptr, p, 1, 0, 1400, 4)));
    CHECK(empty(vectors.pack(h, nullptr, 1, 0, 1400, 4)));
    CHECK(empty(vectors.pack(h, p, 0, 0, 1400, 4)));
    CHECK(empty(vectors.pack(h, p, 1, 1400, 1400, 4)));
    CHECK(empty(vectors.pack(h, p, 2, 1, 1400, 4)));
    CHECK(empty(vectors.pack(h, p, 1, 0, 0, 4)));
    CHECK(empty(vectors.pack(h, p, 1, 0, 1399, 4)));
#if defined(_WIN64)
    CHECK(empty(vectors.pack(h, p, size_t(UINT32_MAX) + 1, 0, 1400, 4)));
#endif
    for (size_t limit : {0u, 1u, 3u, 5u, 9u, 16u}) {
        CHECK(empty(vectors.pack(h, p, 1, 0, 1400, limit)));
    }
}

static bool run(size_t chunk, size_t limit) {
    Socket rx, tx;
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int addrLen = sizeof(local);
    auto addr = reinterpret_cast<sockaddr*>(&local);
    CHECK(bind(rx.value, addr, addrLen) == 0);
    CHECK(getsockname(rx.value, addr, &addrLen) == 0);
    CHECK(connect(tx.value, addr, addrLen) == 0);
    const DWORD timeout = 750;
    CHECK(setsockopt(rx.value, SOL_SOCKET, SO_RCVTIMEO,
                     reinterpret_cast<const char*>(&timeout), sizeof(timeout)) == 0);
    const auto segment = DxjpBatch::header + chunk;
    auto setSize = [&](DWORD n) {
        return setsockopt(tx.value, IPPROTO_UDP, UDP_SEND_MSG_SIZE,
                          reinterpret_cast<const char*>(&n), sizeof(n)) == 0;
    };
    std::array<unsigned char, DxjpBatch::header> h{'D','X','J','P',0,1,0,48};
    for (size_t i = 8; i < h.size(); ++i) h[i] = static_cast<unsigned char>(i * 37);
    const auto oldHeader = h;
    std::vector<unsigned char> input(259 * chunk + 23);
    for (size_t i = 0; i < input.size(); ++i)
        input[i] = static_cast<unsigned char>((i * 67) ^ (i >> 8));
    const auto original = input;
    DxjpBatch reference;
    DxjpVectors vectors;
    unsigned calls = 0, segmented = 0, fallback = 0;
    bool supported = setSize(static_cast<DWORD>(segment));
    // Exercise the ordinary per-datagram fallback even on a capable stack.
    for (bool request : {true, false}) {
        if (!request && supported) CHECK(setSize(0));
        for (size_t size : {size_t(1), chunk - 1, chunk, chunk + 1,
                            limit * chunk - 1, limit * chunk, limit * chunk + 1,
                            17 * chunk + 42, input.size()}) {
            for (size_t off = 0; off < size;) {
                const auto block = vectors.pack(h.data(), input.data(), size, off, chunk, limit);
                const auto end = (std::min)(size, off + limit * chunk);
                const auto gold = reference.pack(h.data(), original.data(), end, off, chunk);
                CHECK(block.parts && block.parts == gold.parts && block.parts <= limit);
                CHECK(block.wire == gold.wire && block.payload == gold.payload);
                bool batch = request && supported;
                if (batch) {
                    DWORD sent = 0;
                    const int result = WSASend(tx.value, vectors.parts.data(), 2 * block.parts,
                                               &sent, 0, nullptr, nullptr);
                    if (result == SOCKET_ERROR) {
                        const int err = WSAGetLastError();
                        CHECK(err == WSAEMSGSIZE || err == WSAEINVAL || err == WSAEOPNOTSUPP);
                        CHECK(setSize(0));
                        batch = supported = false;
                    } else {
                        CHECK(sent == gold.wire);
                        ++calls;
                    }
                }
                for (size_t i = 0; i < block.parts; ++i) {
                    auto parts = vectors.parts.data() + 2 * i;
                    const auto from = i * segment;
                    const auto n = (std::min)(segment, gold.wire - from);
                    const auto* expected = reference.data.data() + from;
                    CHECK(parts[0].len == h.size() && parts[1].len == n - h.size());
                    CHECK(!std::memcmp(parts[0].buf, expected, h.size()));
                    CHECK(parts[1].buf == reinterpret_cast<char*>(input.data() + off + i * chunk));
                    if (!batch) {
                        DWORD sent = 0;
                        CHECK(WSASend(tx.value, parts, 2, &sent, 0, nullptr, nullptr) == 0);
                        CHECK(sent == n);
                        ++fallback;
                    } else {
                        ++segmented;
                    }
                    char buf[1448];
                    CHECK(recv(rx.value, buf, sizeof(buf), 0) == static_cast<int>(n));
                    CHECK(!std::memcmp(buf, expected, n));
                }
                off += block.payload;
            }
        }
        CHECK(h == oldHeader && input == original);
    }
    u_long pending = 0;
    CHECK(ioctlsocket(rx.value, FIONREAD, &pending) == 0 && pending == 0);
    std::printf("payload=%zu limit=%zu batchCalls=%u segmented=%u fallback=%u\n",
                chunk, limit, calls, segmented, fallback);
    CHECK(!supported || (segmented == fallback && calls < segmented));
    return supported;
}

int main() {
    WSADATA data{};
    CHECK(WSAStartup(MAKEWORD(2, 2), &data) == 0);
    invalidInputs();
    bool all = true;
    for (size_t chunk : {1200u, 1400u}) {
        for (size_t limit : {2u, 4u, 8u}) all &= run(chunk, limit);
    }
    CHECK(WSACleanup() == 0);
    return all ? 0 : 77;
}

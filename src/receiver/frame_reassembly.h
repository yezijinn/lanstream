#pragma once

#include "../common/protocol.h"

#include <array>
#include <vector>

// Each receive thread owns a reassembler. Fragments use a contiguous buffer in
// arrival order, so an in-order frame can be decoded directly from its slot.
class FrameReassembly {
public:
    static constexpr size_t kMaxInflight = 64;
    static constexpr uint64_t kTimeoutMs = 1000;

    FrameReassembly() = default;
    FrameReassembly(const FrameReassembly&) = delete;
    FrameReassembly& operator=(const FrameReassembly&) = delete;

    struct Result {
        const unsigned char* data = nullptr;
        size_t size = 0;
        const char* error = nullptr;
        bool evicted = false;
    };

    // The caller has checked that the packet contains the declared payload.
    // Result data stays valid until the next call to push().
    Result push(const ether_stream::FrameHeader& header, uint64_t source,
                const unsigned char* payload, uint64_t now) {
        if (header.frag_count == 0 || header.frag_index >= header.frag_count) {
            return {nullptr, 0, "分片序号越界"};
        }
        if (header.frag_count > kMaxFragments || header.frame_size > kMaxFrameSize) {
            return {nullptr, 0, "分片数或帧大小超限"};
        }
        if (header.payload_size == 0 || header.payload_size > header.frame_size ||
            header.frame_size < header.frag_count) {
            return {nullptr, 0, "分片长度与整帧长度不符"};
        }

        Result result;
        Slot& slot = findSlot(header.frame_seq, source, result.evicted);
        if (!slot.active || result.evicted) {
            slot.reset(header, source, now);
        } else if (slot.frameSize != header.frame_size ||
                   slot.fragments.size() != header.frag_count) {
            slot.active = false;
            result.error = "同一来源的帧序号对应了不一致的整帧长度或分片数";
            return result;
        }

        auto& fragment = slot.fragments[header.frag_index];
        if (fragment.length != 0) return result;
        const size_t remaining = slot.frameSize - slot.bytes.size();
        const size_t missing = slot.fragments.size() - slot.received - 1;
        if (header.payload_size + missing > remaining ||
            (missing == 0 && header.payload_size != remaining)) {
            slot.active = false;
            result.error = "实际分片总长度与整帧声明长度不符";
            return result;
        }
        fragment = {slot.bytes.size(), header.payload_size};
        slot.bytes.insert(slot.bytes.end(), payload, payload + header.payload_size);
        slot.inOrder = slot.inOrder && slot.received == header.frag_index;
        ++slot.received;
        if (missing != 0) return result;

        slot.active = false;
        if (slot.inOrder) {
            result.data = slot.bytes.data();
        } else {
            ordered_.clear();
            ordered_.reserve(slot.frameSize);
            for (const auto& part : slot.fragments) {
                const auto* begin = slot.bytes.data() + part.offset;
                ordered_.insert(ordered_.end(), begin, begin + part.length);
            }
            result.data = ordered_.data();
        }
        result.size = slot.frameSize;
        return result;
    }

    template<class OnExpire>
    void expire(uint64_t now, OnExpire onExpire) {
        // A bounded scan once per interval also cleans up when packets stop.
        if (now < nextExpiryCheck_) return;
        nextExpiryCheck_ = now + 50;
        for (auto& slot : slots_) {
            if (!slot.active || now - slot.started < kTimeoutMs) continue;
            slot.active = false;
            onExpire(slot.sequence);
        }
    }

private:
    static constexpr uint32_t kMaxFragments = 4096;
    static constexpr uint32_t kMaxFrameSize = 8u * 1024u * 1024u;

    struct Fragment {
        size_t offset;
        size_t length;
    };

    struct Slot {
        std::vector<unsigned char> bytes;
        std::vector<Fragment> fragments;
        uint64_t source = 0;
        uint64_t started = 0;
        uint32_t sequence = 0;
        uint32_t frameSize = 0;
        uint16_t received = 0;
        bool active = false;
        bool inOrder = true;

        void reset(const ether_stream::FrameHeader& header, uint64_t key, uint64_t now) {
            bytes.clear();
            bytes.reserve(header.frame_size);
            fragments.assign(header.frag_count, Fragment{});
            source = key;
            started = now;
            sequence = header.frame_seq;
            frameSize = header.frame_size;
            received = 0;
            active = true;
            inOrder = true;
        }

        bool matches(uint32_t seq, uint64_t key) const {
            return active && sequence == seq && source == key;
        }
    };

    Slot& findSlot(uint32_t sequence, uint64_t source, bool& evicted) {
        // Most fragments belong to the last slot touched. If it just completed
        // and no other frames are pending, keep reusing that warm slot.
        if (last_->matches(sequence, source)) return *last_;
        Slot* free = last_->active ? nullptr : last_;
        Slot* oldest = last_;
        for (auto& slot : slots_) {
            if (slot.matches(sequence, source)) {
                last_ = &slot;
                return slot;
            }
            if (!slot.active) {
                if (!free) free = &slot;
            } else if (slot.started < oldest->started) {
                oldest = &slot;
            }
        }
        evicted = free == nullptr;
        last_ = free ? free : oldest;
        return *last_;
    }

    std::array<Slot, kMaxInflight> slots_;
    std::vector<unsigned char> ordered_;
    Slot* last_ = slots_.data();
    uint64_t nextExpiryCheck_ = 0;
};

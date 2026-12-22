#pragma once
#include <cstdint>
#include "capture_rate.h"
#include <limits>
#include <string_view>

namespace ether_stream {
// A successful desktop duplication acquire can describe just the pointer.
// WGC's update count has different semantics and must never reach this counter.
struct DxgiUpdates {
    uint64_t pointerOnly = 0;
    uint64_t merged = 0;
    void record(bool image, bool mouse, unsigned accumulated) noexcept {
        if (!image) {
            if (mouse) ++pointerOnly;
        } else if (accumulated > 1) {
            merged += accumulated - 1;
        }
    }
};

// The UI and MCP consume the same complete engine log record. Unknown or
// incomplete snapshots remain absent rather than being reported as zero.
struct CaptureCounters : DxgiUpdates {
    uint64_t replaced = 0;
    uint64_t skipped = 0;
    uint64_t dropped = 0;
    uint64_t cancelledOnStop = 0;
    uint64_t mergeWaits = 0;
    uint64_t predictionWaits = 0;
    uint64_t predictionBypasses = 0;
    CaptureRate rate;
    bool valid = false;
    bool complete = false;

    bool update(std::wstring_view line) noexcept {
        constexpr std::wstring_view marker = L" 跳过=";
        const auto pos = line.find(marker);
        const bool closing = line.substr(0,pos) == L"[停发统计]";
        if (pos == line.npos || (!closing && line.find(L"[统计] FPS=") == line.npos)) return false;
        constexpr std::wstring_view live = L" 采集统计=";
        const auto found = line.find(live);
        line.remove_prefix(found == line.npos ? pos : found);
        auto field = [&](std::wstring_view name, uint64_t& value) {
            if (line.substr(0, name.size()) != name) return false;
            line.remove_prefix(name.size());
            size_t n = 0;
            while (n < line.size() && line[n] >= L'0' && line[n] <= L'9') {
                const auto digit = static_cast<unsigned>(line[n++] - L'0');
                if (value > ((std::numeric_limits<uint64_t>::max)() - digit) / 10) return false;
                value = value * 10 + digit;
            }
            line.remove_prefix(n);
            return n != 0;
        };
        CaptureCounters next;
        if (found != line.npos) {
            uint64_t input=0, span=0, state=0, trial=0;
            if (found > pos || !field(live,input) || !field(L",",span) || !field(L",",state) ||
                !field(L",",trial) || input > 1000000 || span < 1900 || span > 7000 ||
                state > CaptureRate::OutputLimited || trial > 240 ||
                (trial && state != CaptureRate::InputLimited) ||
                (state != CaptureRate::Observing && span < 3800)) return false;
            next.rate = {static_cast<CaptureRate::State>(state),static_cast<unsigned>(input),
                         static_cast<unsigned>(trial),static_cast<unsigned>(span)};
        }
        if (!field(marker, next.skipped) || !field(L" 丢帧=", next.dropped) ||
            !field(L" 纯指针=", next.pointerOnly) || !field(L" 桌面合并=", next.merged) ||
            !field(L" 排队覆盖=", next.replaced) || !field(L" 防合并等待=", next.mergeWaits) ||
            !field(L" 预测等待=", next.predictionWaits) || !field(L" 预测直取=", next.predictionBypasses) ||
            (closing && !field(L" 停发取消=", next.cancelledOnStop)) ||
            !line.empty()) return false;
        if (closing && next.replaced > next.dropped) return false;
        next.complete = closing;
        next.valid = true;
        *this = next;
        return true;
    }
};
} // namespace ether_stream

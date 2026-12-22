#pragma once
#include <cstdint>
#include <array>
#include <algorithm>

namespace ether_stream {
// Optional throughput mode. At native display rate, request the next image
// after the expected flip. Only arm after observing both cursor activity and
// accumulation. Consume the deadline once, always after ReleaseFrame.
class DxgiMergeGuard {
    uint64_t interval_ = 0;
    uint64_t mouseAt_ = 0;
    uint64_t previous_ = 0;
    uint64_t due_ = 0;
    uint64_t phase_ = 0;
    unsigned stable_ = 0;
    bool armed_ = false;
    bool predict_ = false;
public:
    enum class Action { None, Fixed, Predicted, Bypass };
private:
    Action action_ = Action::None;
    std::array<unsigned,7> periods_{};
    unsigned count_ = 0, index_ = 0;

    void pointer(uint64_t stamp, uint64_t now) noexcept {
        if (!stamp || stamp > now || stamp <= mouseAt_ || now - stamp > 100000) return;
        const auto elapsed = stamp - mouseAt_;
        if (!mouseAt_ || elapsed > 100000) {
            index_ = count_ = 0;
        } else {
            periods_[index_] = static_cast<unsigned>(elapsed);
            if (++index_ == periods_.size()) index_ = 0;
            if (count_ < periods_.size()) ++count_;
        }
        mouseAt_ = stamp;
    }

    // Smooth the display phase, not the raw acquisition clock. A late
    // wake must not push the next deadline back by the same amount.
    void updatePhase(uint64_t present, unsigned updates) noexcept {
        if (!phase_ || updates < 1 || updates > 3 || present <= previous_) {
            phase_ = present;
            return;
        }
        const auto expected = phase_ + updates * interval_;
        const auto delta = present > expected ? present - expected : expected - present;
        if (delta > 3 * interval_ / 4) {
            phase_ = present;
            return;
        }
        phase_ = present > expected ? expected + delta / 8 : expected - delta / 8;
    }

    uint64_t deadline(uint64_t present) noexcept {
        const uint64_t slack = interval_ * 14 / 100;
        const auto fallback = present + interval_ + (slack < 600 ? slack : 600);
        action_ = Action::Fixed;
        if (!predict_ || count_ != periods_.size()) return fallback;
        // Sparse, regular updates leave time for immediate acquisition on
        // intervening refreshes. Never extrapolate a delayed/missing tick.
        auto v = periods_;
        std::sort(v.begin(), v.end());
        const uint64_t period = v[3];
        if (period <= interval_ || period > 6 * interval_ || v[5] - v[1] > interval_ / 3)
            return fallback;
        action_ = Action::Bypass;
        const uint64_t next = mouseAt_ + period;
        if (next <= phase_) return 0;
        const auto ahead = next - phase_;
        if (ahead < interval_*7/10 || ahead > interval_*5/4) return 0;
        // The pointer estimates risk only. Chasing a late cursor tick can
        // instead merge the *following* image. Cap at 1.25 refresh periods.
        const auto target = phase_ + interval_ + interval_ / 5;
        const auto limit = present + interval_ + interval_ / 4;
        action_ = Action::Predicted;
        return target < limit ? target : limit;
    }
public:
    void configure(unsigned refresh, unsigned target, bool predict = false) noexcept {
        *this = {};
        predict_ = predict;
        if (refresh >= 144 && refresh <= 480 && target >= refresh)
            interval_ = (1000000u + refresh / 2) / refresh;
    }
    bool enabled() const noexcept { return interval_ != 0; }

    Action action() const noexcept { return action_; }

    // Use QPC timestamps converted to us for both image and cursor updates.
    // No cursor coordinates or input hooks are needed.
    void observe(uint64_t now, uint64_t present, uint64_t mouse, unsigned updates) noexcept {
        action_ = Action::None;
        due_ = 0;
        if (!interval_) return;
        if (predict_) pointer(mouse, now);
        else if (mouse) mouseAt_ = now; // Keep the existing fixed guard clock.
        if (!mouseAt_ || now < mouseAt_ || now - mouseAt_ > 100000) armed_ = false;
        if (!present) return;
        if (predict_) updatePhase(present, updates);
        if (!previous_ || present <= previous_ || present > now + 1 ||
            now - (present < now ? present : now) >= interval_ ||
            present - previous_ > 4 * interval_) {
            stable_ = 0;
            previous_ = present;
            armed_ = false;
            return;
        }
        const uint64_t elapsed = present - previous_;
        previous_ = present;
        if (updates == 1 && elapsed >= interval_/2 && elapsed <= interval_ + interval_/2) {
            if (stable_ < 4) ++stable_;
        } else if (updates == 2 && stable_ >= 4 && mouseAt_ && now >= mouseAt_ &&
                   now - mouseAt_ <= 100000 && elapsed >= interval_ && elapsed <= 3*interval_) {
            armed_ = true;
        } else {
            stable_ = 0;
            armed_ = false;
        }
        if (armed_) due_ = deadline(present);
    }

    uint64_t takeWaitUs(uint64_t now) noexcept {
        const auto target = due_;
        due_ = 0;
        const auto limit = predict_ ? interval_ + interval_/2 : interval_ + 600;
        if (target <= now || target - now > limit) return 0;
        return target - now;
    }
};
} // namespace ether_stream

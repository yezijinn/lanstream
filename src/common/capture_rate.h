#pragma once
#include <cstdint>

namespace ether_stream {
// This runs on the statistics thread only. The count is measured before
// throttling and excludes pointer-only notices. It is not a source frame ID.
struct CaptureRate {
    enum State : unsigned { Observing, InputLimited, OutputLimited };
    State state = Observing;
    unsigned inputTenths = 0;
    unsigned tryFps = 0;
    unsigned spanMs = 0;

    const char* name() const noexcept {
        return state == InputLimited ? "inputLimited" :
               state == OutputLimited ? "outputLimited" : "observing";
    }
};

class CaptureRateMonitor {
    struct Sample {
        uint64_t arrivals = 0, sent = 0;
        double ms = 0;
        unsigned target = 0;
    } last_;

    static unsigned trialRate(double available, unsigned target) noexcept {
        // Retain headroom and never recommend a higher rate than requested.
        const unsigned budget = static_cast<unsigned>(available * .95);
        constexpr unsigned steps[] = {240,200,165,144,120,90,60,50,30};
        for (unsigned fps : steps)
            if (fps < target && fps <= budget) return fps;
        return 0;
    }
public:
    CaptureRate observe(unsigned target, uint64_t arrivals, uint64_t sent, double ms) noexcept {
        const Sample prev = last_;
        last_ = {};
        // Do not interpret a suspended app, a paused scene, or a very low
        // cap as a sustained shortfall. Each interval normally lasts 2 s.
        if (target < 30 || target > 1000 || !(ms >= 1900. && ms <= 3500.) ||
            arrivals > 100000 || sent > 100000) return {};
        const double expected = target * ms / 1000.;
        if (arrivals < .5 * expected) return {};
        last_ = {arrivals,sent,ms,target};
        const bool pair = prev.target == target;
        const auto duration = ms + (pair ? prev.ms : 0.);
        const double input = (arrivals + (pair ? prev.arrivals : 0)) * 1000. / duration;
        CaptureRate r;
        r.inputTenths = static_cast<unsigned>(input * 10. + .5);
        r.spanMs = static_cast<unsigned>(duration + .5);
        if (!pair) return r;
        const auto previousExpected = target * prev.ms / 1000.;
        const double output = (sent + prev.sent) * 1000. / duration;
        // Warn halfway to a 5% gap. A third quiet window or one early
        // capture must not hide a deficit in two consecutive intervals.
        constexpr double warn = .975;
        if (output >= warn * target || sent >= .99 * expected ||
            prev.sent >= .99 * previousExpected) return r;
        if (input < warn * target && arrivals < .99 * expected &&
            prev.arrivals < .99 * previousExpected) {
            r.state = CaptureRate::InputLimited;
            r.tryFps = trialRate(input,target);
        } else if (input >= .99 * target && arrivals >= .95 * expected &&
                   prev.arrivals >= .95 * previousExpected) {
            r.state = CaptureRate::OutputLimited;
        }
        return r;
    }
};
} // namespace ether_stream

#pragma once

namespace automation {
// Fixture units: 44 px sinusoidal half amplitude, 0.35 px per raw count.
// Reversal must span at least half the amplitude in BOTH directions.
// Largest excursions do not accumulate back-and-forth single-count jitter.
struct DriftEvidence {
    static constexpr double amplitude = 44;
    static constexpr double pan = .35;
    long long x=0,low=0,high=0,left=0,right=0;
    constexpr void add(int dx) {
        x+=dx;
        if(x<low)low=x;
        if(x>high)high=x;
        if(x-low>right)right=x-low;
        if(high-x>left)left=high-x;
    }
    constexpr bool valid() const {
        return left*pan >= amplitude*.5 && right*pan >= amplitude*.5;
    }
};
}

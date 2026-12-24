#pragma once
#include <algorithm>
#include <cmath>
#include <vector>

namespace automation {
// Interpolate across a short band for ranking only. Preserve nearest-rank
// P95 in exported measurements and weight large excursions separately.
inline double sceneTail(const std::vector<double>& sorted) {
    if(sorted.empty()) return 0.;
    double sum=0.;
    for(double q:{.90,.92,.94,.96,.98}){
        const double x=q*static_cast<double>(sorted.size()-1);
        auto i=static_cast<std::size_t>(x);
        sum+=sorted[i]+(x-static_cast<double>(i))*
            (sorted[std::min(i+1,sorted.size()-1)]-sorted[i]);
    }
    return sum/5.;
}

inline double repeatCost(double a,double b){
    return .65*std::max(a,b)+.35*std::min(a,b);
}
}

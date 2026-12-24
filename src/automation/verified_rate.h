#pragma once
#include <algorithm>
namespace automation {
// The ceiling is a real test point, not a post-hoc clamp of a faster run.
// The binary fallback assumes sustained throughput is monotone; always
// require a fresh long run before the caller publishes any result.
template<class Probe>
int verifiedRate(int ceiling,Probe probe){
    ceiling=std::min(240,ceiling);
    if(ceiling<15)return 0;
    if(probe(ceiling))return ceiling;
    int low=14,high=ceiling;
    while(high-low>1){
        const int mid=low+(high-low)/2;
        if(probe(mid))low=mid;
        else high=mid;
    }
    return low==14?0:low;
}
}

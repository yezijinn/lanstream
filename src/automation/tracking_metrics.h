#pragma once
#include <cmath>
#include <algorithm>
#include <vector>

namespace automation {
// Fixed duration, integer cycles, no discontinuity at the stop.
struct RateCandidate {
    int gain=0;
    double cost=0;
    void consider(int percent,double score,bool valid) {
        if(valid && (!gain || score<cost || (score==cost && percent<gain))){
            gain=percent;
            cost=score;
        }
    }
};
inline const char* invalidProbe(bool receiving,bool ready,long long age,bool detected){
    if(!receiving)return "not_receiving";
    if(!ready)return "inference_not_ready";
    if(age<0)return "no_result";
    if(age>150)return "stale_result";
    return detected?nullptr:"missing_category";
}
struct TrackingMetrics {
    std::vector<double> errors;
    double mean=0,p95=0,overshoot=0,vertical=0,path=0,travel=0;
    double previousCamera=0,previousWorld=0,excess=0;
    int duration=0,maxGap=0;
    void sample(int ms,double world,double x,double y) {
        maxGap=std::max(maxGap,ms-duration);
        duration=ms;
        if(ms<3000){
            double camera=world-x;
            travel+=std::abs(world-previousWorld);
            path+=std::abs(camera-previousCamera);
            previousWorld=world;previousCamera=camera;
            vertical=std::max(vertical,std::abs(y));

            double err=std::hypot(x,y);
            errors.push_back(err);mean+=err;
        } else {
            // Both trajectories approach zero from the left. Negative residual
            // after stopping means the camera crossed the reference.
            overshoot=std::max(overshoot,-x);
        }
    }
    void finish(){
        if(errors.empty())return;
        std::sort(errors.begin(),errors.end());
        p95=errors[static_cast<size_t>(std::ceil(.95*errors.size()))-1];
        mean/=errors.size();
        excess=std::max(0.0,path- travel)/std::max(1.0,travel);
    }
    bool qualifies(bool fast) const {
        return duration>=3650 && maxGap<=100 && errors.size()>=140 &&
               travel>=(fast?440:140) && vertical<=5 && overshoot<=4 &&
               excess<=.20 && p95<=(fast?24:12);
    }
    double score() const {return mean+.3*p95+overshoot+20*excess+.5*vertical;}
    bool comparable(const TrackingMetrics& base) const {
        return mean<=base.mean*1.10+0.5 && p95<=base.p95*1.10+1 &&
               overshoot<=base.overshoot+2 && excess<=base.excess+.08;
    }
};
}

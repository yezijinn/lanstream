#pragma once
#include <algorithm>
#include <cmath>
#include <string_view>

namespace automation {
inline constexpr const char* motionNames="static/drift/jump/crouch/run/turn/fly/wall/circle/step/mixed";
inline constexpr std::string_view stages[]={"static","drift","jump","crouch","run","turn","fly","wall"};
inline bool validMotion(std::string_view name) {
    for(auto tag:stages) if(name==tag) return true;
    return name=="circle" || name=="step" || name=="mixed";
}
// Signed width encodes which side occludes the target; mirror both motion and cover.
inline int wallPixels(double cover,bool mirror){
    int n=static_cast<int>(std::lround(28*std::clamp(cover,0.,1.)));
    return mirror?-n:n;
}
struct Pose { double x=0,y=0,squat=0,cover=0; int stage=-1; };
inline Pose targetPose(std::string_view name,double t,double amplitude,double speed) {
    constexpr double tau=6.283185307179586;
    double u=t*speed-std::floor(t*speed);
    Pose p;
    const bool mirror=name=="mixedMirror";
    if(name=="mixed" || mirror){
        p.stage=(std::min)(7,static_cast<int>(8*u));
        name=stages[p.stage];
        u=8*u-p.stage;
    }
    const double wave=std::sin(tau*u), bend=0.5-0.5*std::cos(tau*u);
    if(name=="jump"){
        double v=std::clamp((u-.1)/.8,0.,1.);
        p.y=-4*v*(1-v); p.x=.35*wave;
        // Brief compression on landing, with zero displacement at stage boundaries.
        if(u>.9){
            double landing=std::sin(tau*(u-.9)*5);
            p.squat=.25*landing*landing; p.y+=.48*p.squat;
        }
    } else if(name=="crouch"){
        double v=std::clamp((std::min)(u,1-u)*4,0.,1.);
        p.squat=v*v*(3-2*v); p.y=.48*p.squat;
    } else if(name=="turn"){
        p.x=std::sin(tau*u+.36*std::sin(tau*u)); p.y=.12*bend;
    } else if(name=="wall"){
        p.x=.85*bend; p.cover=std::clamp((bend-.55)/.45,0.,1.);
        p.squat=.35*p.cover; p.y=.48*p.squat;
    } else if(name=="step") p.x=u<.5?1:-1;
    else if(name=="drift") p.x=wave;
    else if(name=="run"){
        p.x=4*std::abs(u-std::floor(u+.5)) - 1;
        if(p.stage>=0)p.x=1-4*std::abs((u+.25)-std::floor(u+.75));
        p.y=.065*std::sin(4*tau*u);
    } else if(name=="fly"){
        p.x=.6*wave+.4*std::sin(2*tau*u);
        p.y=-.65*bend+.3*std::sin(3*tau*u);
    } else if(name=="circle"){
        p.x=std::cos(tau*u); p.y=std::sin(tau*u);
    } else if(name=="trackStop") p.x=t>=3?0:wave;
    p.x*=mirror ? -amplitude : amplitude; p.y*=amplitude;
    return p;
}
}

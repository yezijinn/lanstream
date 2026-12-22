#include "../src/automation/target_motion.h"
#include <cassert>
#include <cstdio>
using namespace automation;
int main(){
    assert(!validMotion("bogus") && !validMotion("trackStop"));
    for(auto s:stages)assert(validMotion(s));
    for(int fps:{165,200,240}){
        Pose last{};
        int counts[8]={};
        for(int i=0;i<fps*64/10;i++){
            Pose p=targetPose("mixed",double(i)/fps,44,1./6.4);
            assert(p.stage>=0 && p.stage<8);
            Pose m=targetPose("mixedMirror",double(i)/fps,44,1./6.4);
            assert(m.x==-p.x && m.y==p.y && m.cover==p.cover && m.squat==p.squat && m.stage==p.stage);
            ++counts[p.stage];
            assert(std::abs(p.x)<=44.001 && std::abs(p.y)<=44.001);
            assert(std::hypot(p.x-last.x,p.y-last.y)<5);
            assert(p.squat>=0 && p.squat<=1 && p.cover>=0 && p.cover<=1);
            last=p;
        }
        for(int n:counts)assert(std::abs(n-fps*.8)<=1);
    }
    assert(targetPose("jump",.5,44,1).y==-44);
    assert(targetPose("wall",.5,44,1).cover>.99);
    assert(targetPose("crouch",.5,44,1).squat==1);
    assert(targetPose("trackStop",3.1,44,1).x==0);
    assert(wallPixels(1,true)==-28 && wallPixels(1,false)==28);
    assert(targetPose("jump",.95,44,1).squat>.24);
    assert(targetPose("wall",.5,44,1).squat>.34);
    puts("PASS mixed motion at 165/200/240");
}

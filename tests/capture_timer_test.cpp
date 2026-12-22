#include "../src/sender/capture_timer.h"
#include "../src/sender/high_refresh_profile.h"
#include <cassert>
#include <cstdio>
using Timer=ether_stream::CaptureTimer;
using ether_stream::preferMappedYield;
static_assert(preferMappedYield(true,320,165,88,true,false,false));
static_assert(!preferMappedYield(true,320,200,88,true,false,false));
static_assert(preferMappedYield(true,320,240,88,true,false,false));
static_assert(!preferMappedYield(true,320,240,88,true,false,true));
static_assert(!preferMappedYield(true,320,240,88,false,false,false));
static_assert(!preferMappedYield(true,320,240,88,true,true,false));
static_assert(!preferMappedYield(true,320,240,87,true,false,false));
static_assert(!preferMappedYield(true,320,239,88,true,false,false));
static_assert(!preferMappedYield(false,320,240,88,true,false,false));
static_assert(!preferMappedYield(false,320,165,88,true,false,false));
static_assert(!preferMappedYield(true,640,165,88,true,false,false));
static_assert(!preferMappedYield(true,320,165,90,true,false,false));
static_assert(!preferMappedYield(true,320,165,88,false,false,false));
static_assert(!preferMappedYield(true,320,165,88,true,true,false));
static_assert(!preferMappedYield(true,320,165,88,true,false,true));
static ULONG minimum=5000, granted=5000, requested=0, released=0;
static LONG result=0;
static LONG NTAPI query(PULONG maximum,PULONG best,PULONG current) {
    *maximum=156250;
    *best=minimum;
    *current=5000;
    return 0;
}
static LONG NTAPI request(ULONG desired, BOOLEAN set, PULONG actual) {
    assert(desired==Timer::interval);
    if(set) ++requested;
    else ++released;
    *actual=granted;
    return result;
}
int main() {
    static_assert(Timer::eligible(165,165) && Timer::eligible(240,200));
    static_assert(!Timer::eligible(144,240) && !Timer::eligible(240,144));
    static_assert(!Timer::eligible(0,0));
    {
        Timer timer;
        assert(!timer.active() && !timer.acquire(nullptr,request) && !timer.acquire(query,nullptr));
        minimum=10000;
        assert(!timer.acquire(query,request) && !requested && !released);
        minimum=5000;
        result=-1;
        assert(!timer.acquire(query,request) && !timer.active() && requested==1 && !released);
        result=0;
        granted=10000;
        assert(!timer.acquire(query,request) && !timer.active() && released==1);
        granted=5000;
        assert(timer.acquire(query,request) && timer.acquire(query,request) && requested==3);
        result=-1;
        assert(!timer.release() && timer.active());
        result=0;
        assert(timer.release() && timer.release() && !timer.active() && released==3);
        assert(timer.acquire(query,request));
    }
    assert(requested==4 && released==4);
    std::puts("Timer eligibility, fallback, ownership and release checks passed");
}

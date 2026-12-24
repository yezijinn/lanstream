#include "../src/automation/supply_gate.h"
#include <cassert>
#include <cstdio>
int main(){
    using automation::insufficientSupply;
    assert(insufficientSupply(2385,2400));
    assert(insufficientSupply(2387,2400));
    assert(!insufficientSupply(2388,2400));
    assert(!insufficientSupply(2397,2400));
    int cases=0;
    for(int hz=15;hz<=240;++hz){
        for(int sent=0;sent<=hz*10;++sent){
            assert(insufficientSupply(sent,hz*10)==(sent*1000<hz*10*995));
            ++cases;
        }
    }
    std::printf("PASS %d boundaries, 2385/2400 triggers retry, 2388/2400 passes\n",cases);
}

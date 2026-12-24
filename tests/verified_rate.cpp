#include "../src/automation/verified_rate.h"
#include <cassert>
#include <cstdio>
int main(){
    int cases=0;
    for(int hz=24;hz<=1000;++hz)for(int cap=0;cap<=260;++cap){
        int calls=0;
        bool passed[241]{};
        int rate=automation::verifiedRate(hz,[&](int f){
            assert(f>=15 && f<=hz && f<=240);
            if(!calls)assert(f==std::min(hz,240));
            ++calls;
            return passed[f]=(f<=cap);
        });
        assert(rate==(cap<15?0:std::min({hz,cap,240})));
        assert(!rate || passed[rate]);
        assert(calls<=9);
        ++cases;
    }
    int retries=0;
    assert(!automation::verifiedRate(14,[&](int){++retries;return true;}));
    assert(!retries);
    printf("PASS %d monotone refresh/capacity cases and sub-minimum guard\n",cases);
}

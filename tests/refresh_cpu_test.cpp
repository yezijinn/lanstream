#include "../src/sender/refresh_cpu.h"
#include <cstdio>
#include <cassert>
int main(int argc,char**) {
    using namespace ether_stream;
    RefreshCpu a;
    a.total=23; a.votes[7]=23; assert(a.winner()<0);
    a.total=30; a.votes[7]=26; assert(a.winner()<0);
    a.votes[7]=27; assert(a.winner()==7);
    a.invalid=true; assert(a.winner()<0);
    SYSTEM_LOGICAL_PROCESSOR_INFORMATION rows[7]{};
    for (unsigned i=0;i<7;i++) {
        rows[i].Relationship=RelationProcessorCore;
        rows[i].ProcessorMask=DWORD_PTR(1)<<i;
    }
    rows[3].ProcessorMask |= 0x80;
    assert(SpareCore::choose(rows,7,255,255,7)==119);
    assert(!SpareCore::choose(rows,7,255,255,64));
    assert(!SpareCore::choose(rows,7,255,255,9));
    assert(!SpareCore::choose(rows,7,127,255,7));
    if (argc>1) {
        RefreshCpu b;
        auto rc=b.sample(); for(int i=0;i<64;++i) if(b.votes[i]) std::printf("%d:%u ",i,b.votes[i]);
        std::printf("rc=%lu total=%u cpu=%d\n",rc,b.total,b.winner());
    }
}

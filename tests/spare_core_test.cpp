#include "../src/sender/spare_core.h"
#include <cassert>

int main() {
    SYSTEM_LOGICAL_PROCESSOR_INFORMATION rows[9]{};
    // Nonadjacent SMT siblings and sparse logical processor numbering.
    rows[0].Relationship=RelationCache;
    rows[0].ProcessorMask=0xffff;
    rows[1].Relationship=RelationProcessorCore;
    rows[1].ProcessorMask=0x101;
    for (int i=2; i<=7; ++i) {
        rows[i].Relationship=RelationProcessorCore;
        rows[i].ProcessorMask=DWORD_PTR(1)<<i;
    }
    using ether_stream::SpareCore;
    assert(SpareCore::choose(rows,8,0x1fd,0x1fd)==0xfc);
    assert(!SpareCore::choose(rows,8,0xfc,0x1fd));
    assert(!SpareCore::choose(rows,7,0x17d,0x17d));
    assert(!SpareCore::choose(rows,8,0x1ff,0x1ff));
    assert(!SpareCore::choose(rows,8,0x1fc,0x1fc));
    rows[8]=rows[2];
    assert(!SpareCore::choose(rows,9,0x1fd,0x1fd));
    // Dedicated disposable test process. Must not widen an existing mask.
    DWORD_PTR original=0,system=0,after=0,selected=0;
    assert(GetProcessAffinityMask(GetCurrentProcess(),&original,&system));
    const DWORD result=SpareCore::apply(selected);
    assert(GetProcessAffinityMask(GetCurrentProcess(),&after,&system));
    if (result==ERROR_SUCCESS) {
        assert(!(after&1) && after==selected && (original&after)==after);
        assert(SpareCore::apply(selected)==ERROR_NOT_SUPPORTED);
    } else {
        assert(original==after);
    }
}

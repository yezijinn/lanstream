#include <initializer_list>
#include "../src/sender/ndi_readback.h"
#include <cassert>
using ether_stream::NdiReadbackPolicy;
int main() {
    NdiReadbackPolicy p;
    for (int i=0; i<1024; ++i) {
        assert(p.shouldPoll());
        p.observe(false, 510);
        assert(p.shouldPoll());
        p.observe(true, 540); // Late wake but data was available.
    }
    for (int i=0; i<4; ++i) {
        assert(p.shouldPoll());
        p.observe(false, 720);
    }
    for (int probe=0; probe<8; ++probe) {
        for (int i=0; i<15; ++i) {
            assert(!p.shouldPoll());
            p.observe(false, 350);
        }
        assert(p.shouldPoll());
        p.observe(probe==7, probe==7 ? 120 : 710);
    }
    for (int i=0; i<4; ++i) {
        assert(p.shouldPoll());
        p.observe(false, 810);
    }
    for (const auto us : {300, 349, 350, 320, 120, 110}) {
        assert(!p.shouldPoll());
        p.observe(false, us);
    }
    assert(p.shouldPoll());
}

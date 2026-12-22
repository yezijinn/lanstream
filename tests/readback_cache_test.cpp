#include "../src/sender/readback_cache.h"
#include <cassert>
#include <cstdio>

int main() {
    using ether_stream::ReadbackCache;
    using B = std::vector<uint8_t>;
    constexpr size_t bytes=320*320*4;
    for (bool dual : {false,true}) {
        ReadbackCache cache;
        if (dual) cache.warm(bytes);
        unsigned growth=0;
        for (int i=0;i<10000;++i) {
            B a,b;
            cache.take(a);
            growth+=a.capacity()<bytes;
            a.resize(bytes);
            a[7]=11;
            cache.take(b);
            growth+=b.capacity()<bytes;
            b.resize(bytes);
            b[7]=33;
            assert(a[7]==11 && a.data()!=b.data());
            cache.give(a,false,dual);
            cache.give(b,false,dual);
        }
        assert(growth==(dual ? 0u : 10001u));
        assert(cache.hitsFromSpare==(dual ? 10000u : 0u));
        std::printf("dual=%d growth=%u overlap=%llu\n",int(dual),growth,
                    static_cast<unsigned long long>(cache.hitsFromSpare));
    }
    ReadbackCache c;
    c.warm(bytes);
    for(int n=0;n<100;++n) {
        B x;
        c.take(x);
        assert(x.size()==bytes);
        c.give(x,false,true);
    }
    assert(!c.hitsFromSpare);
    const size_t large=2048*1024+1;
    for (bool ndi : {false,true}) {
        ReadbackCache r;
        r.warm(large);
        B x,y;
        r.take(x);
        assert(x.empty());
        x.resize(large);
        y.resize(large);
        r.give(x,ndi,!ndi);
        r.give(y,ndi,!ndi);
        B first,second;
        r.take(first);
        r.take(second);
        assert(first.size()==large);
        assert(second.empty()!=ndi);
    }
}

#include "../src/sender/dxjp_cadence.h"
#include <cassert>
#include <iostream>
#include <string>
#ifdef NDEBUG
#error Assertions required
#endif
using ether_stream::DxjpCadence;
int main(int argc, char** argv) {
    DxjpCadence c;
    assert(c.take(100,200) && !c.take(3849,200) && c.take(3850,200));
    assert(c.take(10,200) && !c.take(11,200));
    assert(c.take(12,165));
    assert(c.take(13,0) && c.take(13,200));
    c.reset();
    for (unsigned rate : {30u,60u,90u,144u,165u,200u,239u,240u,360u,1000u}) {
        c.reset();
        unsigned count=0;
        for(unsigned i=0;i<100000;++i){
            const auto us=uint64_t(i)*100;
            count+=c.take(us,rate);
            assert(4ull*count*1000000<=4ull*rate*us+5000000);
        }
        assert(count>=rate*10 && count<=rate*10+1);
        assert(c.take(11000000,rate));
        assert(!c.take(11000100,rate));
    }
    c.reset();
    for(unsigned i=0;i<80;++i) assert(c.take(i*6000,200));
    unsigned burst=0;
    for(unsigned i=0;i<32;++i)burst+=c.take(480000+i,200);
    assert(burst==6);
    assert(c.take(520031,200) && !c.take(520032,200));
    if(argc==1) { std::cout<<"cadence checks passed\n"; return 0; }
    if(argc!=2 || std::string(argv[1])!="--replay")return 2;
    unsigned hz;
    uint64_t t;
    std::string key,prev;
    while(std::cin>>key>>hz>>t){
        if(key!=prev){prev=key;c.reset();}
        std::cout<<(c.take(t,hz)?'1':'0');
    }
    return std::cin.eof()?0:3;
}
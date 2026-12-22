#define _CRT_SECURE_NO_WARNINGS
#include "../src/sender/jpeg_bands.h"
#include <vector>
#include <cstdlib>
#include <cstdio>
#include <cassert>
#ifdef NDEBUG
#error test requires assert
#endif
int main(int argc,char** argv){
    auto enc=tjInitCompress();
    assert(enc);
    ether_stream::JpegBands bands;
    ether_stream::JpegBandTiming time{};
    bands.configure(true,&time);
    std::vector<unsigned char> bgra(4*1024*1024),expected(bgra.size()),out(bgra.size());
    unsigned seed=33, count=0, assisted=0;
    unsigned long long bytes=0;
    for(auto& px:bgra){seed=seed*1664525u+1013904223u;px=static_cast<unsigned char>(seed>>24);}
    auto check=[&](int w,int h,int pitch,int q,int sampling){
        auto cap=tjBufSize(w,h,sampling);
        assert(cap<out.size());
        unsigned long len=cap,n=0;
        auto dst=expected.data();
        assert(!tj3Set(enc,TJPARAM_RESTARTROWS,(h+31)/32));
        assert(!tjCompress2(enc,bgra.data(),w,pitch,h,TJPF_BGRA,&dst,&len,sampling,q,TJFLAG_FASTDCT|TJFLAG_NOREALLOC));
        assert(bands.run(enc,out.data(),cap,bgra.data(),w,pitch,h,q,sampling,n));
        assisted+=time.lowerTid==GetCurrentThreadId();
        assert(time.dispatch<=time.lowerBegin && time.lowerBegin<=time.lowerEnd);
        assert(time.dispatch<=time.upperBegin && time.upperBegin<=time.upperEnd);
        assert(time.joined>=time.upperEnd && time.joined>=time.lowerEnd);
        assert(n==len && !std::memcmp(out.data(),expected.data(),n));
        ++count;bytes+=n;
    };
    for(int s:{TJSAMP_420,TJSAMP_440})
        for(int q:{70,88,95,96,100})
            for(int h:{192,193,213,224,255,320,352,416,641,672})
                { check(h+1,h,h*4+32,q,s);check(h,h,h*4+16,q,s); }
    std::printf("random %u %llu\n",count,bytes);
    if(argc==2){
        count=0;bytes=0;
        auto f=std::fopen(argv[1],"rb");assert(f);
        while(std::fread(bgra.data(),409600,1,f)==1)
            for(int s:{TJSAMP_420,TJSAMP_440})check(320,320,1280,88,s);
        assert(std::feof(f) && count>0);
        std::fclose(f);
        std::printf("real %u %llu\n",count,bytes);
    }
    std::printf("assisted %u\n",assisted);
    tjDestroy(enc);
}

// cl /std:c++17 /EHsc /W4 /WX dxjp_batch_test.cpp
#include "../src/sender/dxjp_batch.h"
#include <cassert>
#include <iostream>
#include <vector>
using ether_stream::DxjpBatch;

static void word(unsigned char* dst, size_t value) {
    for (int n=0; n<4; ++n) dst[n]=static_cast<unsigned char>(value>>(24-8*n));
}
static void verify(size_t size, size_t chunk) {
    unsigned char header[DxjpBatch::header]{'D','X','J','P',0,1,0,48};
    word(header+8, 0xfedcba98);
    word(header+16,(size+chunk-1)/chunk);
    word(header+20,size);
    std::vector<unsigned char> input(size);
    for(size_t n=0;n<size;++n) input[n]=static_cast<unsigned char>(n*121);
    DxjpBatch batch;
    size_t offset=0;
    while(offset<size) {
        auto block=batch.pack(header,input.data(),size,offset,chunk);
        assert(block.parts>0 && block.parts<=DxjpBatch::limit);
        assert(block.payload==(std::min)(size-offset,DxjpBatch::limit*chunk));
        assert(block.wire==block.payload+block.parts*sizeof(header));
        assert(block.wire<=batch.data.size());
        for(uint32_t i=0;i<block.parts;++i) {
            const size_t count=(std::min)(chunk,size-offset);
            unsigned char expected[sizeof(header)];
            std::memcpy(expected,header,sizeof(header));
            word(expected+12,offset/chunk);
            word(expected+24,offset);
            word(expected+28,count);
            auto wire=batch.data.data()+i*(chunk+sizeof(header));
            assert(!std::memcmp(expected,wire,sizeof(expected)));
            assert(!std::memcmp(input.data()+offset,wire+sizeof(header),count));
            offset+=count;
        }
    }
    assert(!batch.pack(header,input.data(),size,offset,chunk).parts);
    assert(!batch.pack(header,input.data(),size,0,1401).parts);
    assert(!batch.pack(header,input.data(),size,1,chunk).parts);
    assert(!batch.pack(nullptr,input.data(),size,0,chunk).parts);
}
int main() {
    for(size_t chunk : {1200u,1400u}) {
        for(size_t n=1;n<=17;++n) {
            verify(n*chunk-1,chunk);
            verify(n*chunk,chunk);
            verify(n*chunk+1,chunk);
        }
        verify(0,chunk);
        verify(1,chunk);
        verify(4194304,chunk);
    }
    std::cout<<"DXJP datagram equivalence passed\n";
}

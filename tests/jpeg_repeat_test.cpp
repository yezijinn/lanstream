// cl /nologo /EHsc /W4 /WX /std:c++17 /O2 /MT tests\jpeg_repeat_test.cpp
#include "../src/sender/jpeg_repeat.h"
#include <cassert>
#include <cstdio>
#include <vector>
#ifdef JPEG_REPEAT_CORPUS
#include "../src/sender/jpeg_bands.h"
#endif
#ifdef NDEBUG
#error Assertions required
#endif
struct Buffer {
    uint64_t ticket=1;
    unsigned pitch;
    std::vector<uint8_t> buf;
    uint8_t* pixels;
    Buffer(unsigned w, unsigned pad) : pitch(4*w+pad), buf(size_t(pitch)*w,17), pixels(buf.data()) {}
};

#ifdef JPEG_REPEAT_CORPUS
// Extra regression on a local stream of contiguous 320 x 320 BGRA frames.
// Repeated input uses another slot. Compare the stream with fresh serial JPEG.
static void replay(const char* path) {
    FILE* file = nullptr;
    assert(!fopen_s(&file,path,"rb") && file);
    auto enc=tjInitCompress();
    auto reference=tjInitCompress();
    assert(enc && reference);
    assert(!tj3Set(reference,TJPARAM_RESTARTROWS,10));
    assert(!tj3Set(enc,TJPARAM_RESTARTROWS,10));
    ether_stream::JpegBands bands;
    bands.configure(true,nullptr);
    ether_stream::JpegRepeat<Buffer> cache;
    auto a=std::make_shared<Buffer>(320,0);
    auto b=std::make_shared<Buffer>(320,0);
    const auto cap=tjBufSize(320,320,TJSAMP_420);
    std::vector<uint8_t> output(cap), expected(cap);
    unsigned frames=0, hits=0;
    for (;;) {
        assert(a.use_count()==1);
        ++a->ticket;
        const auto n=std::fread(a->pixels,1,a->buf.size(),file);
        if(!n && std::feof(file)) break;
        assert(n==a->buf.size());
        ++frames;

        auto* dst=expected.data();
        unsigned long count=cap;
        assert(!tjCompress2(reference,a->pixels,320,1280,320,TJPF_BGRA,&dst,&count,
                            TJSAMP_420,88,TJFLAG_FASTDCT|TJFLAG_NOREALLOC));
        for(int copy=0;copy<2;++copy) {
            if(copy) {
                // Like the D3D12 slot pool, never overwrite a retained frame.
                assert(b.use_count()==1);
                ++b->ticket;
                std::memcpy(b->pixels,a->pixels,n);
            }
            const auto& slot=copy ? b : a;
            unsigned long size=cache.consume(slot,320);
            if(size) ++hits;
            else assert(bands.run(enc,output.data(),cap,slot->pixels,320,1280,320,88,TJSAMP_420,size));
            if(size!=count || std::memcmp(output.data(),dst,size)) {
                size_t k=0;
                while(k<size && k<count && output[k]==dst[k]) ++k;
                std::fprintf(stderr,"Failure input %u hit %u slot %d actual %lu reference %lu offset %zu\n",frames,hits,slot==a,size,count,k);
                std::exit(2);
            }
            cache.remember(slot,320,size);
        }
    }
    assert(frames && hits>=frames);
    std::fclose(file);
    tjDestroy(reference);
    tjDestroy(enc);
    std::printf("JPEG 88 exact: %u inputs, %u outputs, %u hits\n",frames,frames*2,hits);
}
int main(int argc, char** argv) {
    if(argc==2) replay(argv[1]);
#else
int main() {
#endif
    ether_stream::JpegRepeat<Buffer> cache;
    unsigned variants=0;
    for(unsigned w : {192u, 193u, 320u, 352u, 512u}) {
        for(unsigned pad : {0u, 8u, 128u}) {
            auto a=std::make_shared<Buffer>(w, pad);
            auto b=std::make_shared<Buffer>(w, 0);
            std::weak_ptr<Buffer> held=a;
            assert(!cache.consume(b,w));
            if(pad) a->pixels[w*4]=0; // Row padding is not part of the crop.
            cache.remember(a,w,1200);
            assert(cache.consume(b,w)==1200);
            assert(!cache.consume(b,w));
            cache.remember(a,w,42);
            assert(!cache.consume(a,w));
            cache.remember(a,w,42);
            ++a->ticket; // Simulate a producer reusing a completed heap too soon.
            assert(!cache.consume(b,w));
            cache.remember(a,w,42);
            assert(!cache.consume(nullptr,w));
            assert(!cache.consume(b,w));
            cache.remember(a,w,42);
            assert(!cache.consume(b,w-1));
            // Even one changed component on an odd pixel must invalidate reuse.
            for(unsigned y : {0u, 1u, w/2, w-1})
                for(unsigned x : {0u, 1u, w/2, w-1})
                    for(unsigned c=0;c<4;c++) {
                        auto& pixel=b->pixels[b->pitch*y+x*4+c];
                        pixel^=1;
                        cache.remember(a,w,1200);
                        assert(!cache.consume(b,w));
                        pixel^=1;
                        assert(!cache.consume(b,w));
                        ++variants;
                    }
            cache.remember(a,w,99);
            a.reset();
            assert(!held.expired());
            assert(cache.consume(b,w)==99);
            assert(held.expired());
        }
    }
    std::printf("jpeg repeat OK, %u single component changes\n",variants);
}

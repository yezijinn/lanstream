#pragma once
#include <turbojpeg.h>
#include <condition_variable>
#include <chrono>
#include <cstdint>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cstring>
#include <mutex>
#include <thread>
#include <emmintrin.h>
#include <vector>

namespace ether_stream {
// libjpeg-turbo uses generic integer downsampling for 4:4:0. Keep its
// RGB conversion and entropy coder; vertically average chroma with the
// exact same round-up rule. Full MCUs only, no custom padding semantics.
class VerticalChroma {
    std::vector<unsigned char> planes_;
public:
    bool compress(tjhandle enc,const unsigned char* src,int w,int pitch,int h,int q,
                  unsigned char* dst,unsigned long& size) {
        // The legacy BGRA encoder forces accurate DCT at Q96 and above.
        if (q>95 || ((w|h)&15)) return false;
        try { planes_.resize(size_t(w)*h*3); } catch (const std::bad_alloc&) {return false;}
        const auto n=size_t(w)*h;
        unsigned char* parts[]={planes_.data(),planes_.data()+n,planes_.data()+2*n};
        int stride[]={w,w,w};
        if(tj3Set(enc,TJPARAM_SUBSAMP,TJSAMP_444) ||
           tj3EncodeYUVPlanes8(enc,src,w,pitch,h,TJPF_BGRA,parts,stride))return false;
        for(int plane=1;plane<=2;++plane) {
            auto p=parts[plane];
            for(int y=0;y<h/2;++y) {
                auto row=p+2*y*w;
                for(int x=0;x<w;x+=16) {
                    auto a=_mm_loadu_si128(reinterpret_cast<const __m128i*>(row+x));
                    auto b=_mm_loadu_si128(reinterpret_cast<const __m128i*>(row+w+x));
                    _mm_storeu_si128(reinterpret_cast<__m128i*>(p+y*w+x),_mm_avg_epu8(a,b));
                }
            }
        }
        size_t bytes=size;
        if(tj3Set(enc,TJPARAM_SUBSAMP,TJSAMP_440) || tj3Set(enc,TJPARAM_QUALITY,q) ||
           tj3Set(enc,TJPARAM_FASTDCT,1) || tj3Set(enc,TJPARAM_NOREALLOC,1) ||
           tj3CompressFromYUVPlanes8(enc,parts,w,stride,h,&dst,&bytes))return false;
        size=static_cast<unsigned long>(bytes);
        return true;
    }
};

// Optional per-frame timestamps. Upper and lower are distinct memory
// locations and the caller reads all of them only after the join.
struct JpegBandTiming {
    uint64_t dispatch=0, upperBegin=0, upperEnd=0, lowerBegin=0, lowerEnd=0, joined=0;
    DWORD lowerTid=0;
    static uint64_t now() noexcept {
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    }
};

// Two independent entropy intervals. The second DC predictor starts at zero,
// exactly as it does after RST0. Only join streams made by our own encoders.
class JpegBands {
    struct Header { size_t height=0, scan=0; unsigned interval=0; };
    static bool header(const unsigned char* p, size_t size, Header& h) {
        if (size<16 || p[0]!=255 || p[1]!=216 || p[size-2]!=255 || p[size-1]!=217) return false;
        for (size_t i=2;i+4<=size && p[i]==255;) {
            unsigned n=256u*p[i+2]+p[i+3];
            if (n<2 || i+2+n>=size-2) return false;
            switch (p[i+1]) {
                case 192: if (n!=17) return false; h.height=i+5; break;
                case 221: if (n!=4) return false; h.interval=256u*p[i+4]+p[i+5]; break;
                case 218: h.scan=i+2+n; return h.height && h.interval && n==12;
                case 224: case 219: case 196: break;
                default: return false;
            }
            i+=2+n;
        }
        return false;
    }
    VerticalChroma upper_, lower_;
    std::mutex mutex_;
    std::condition_variable changed_;
    enum class Job { Idle, Pending, Running };
    Job job_=Job::Idle;
    bool stop_=false, ok_=false, disabled_=false;
    std::thread worker_;
    tjhandle enc_=nullptr;
    unsigned char* bottom_=nullptr;
    unsigned long cap_=0, size_=0;
    const unsigned char* src_=nullptr;
    int w_=0,h_=0,pitch_=0,sampling_=0,q_=0;
    bool assist_=false;
    JpegBandTiming* timing_=nullptr;
    void encodeLower() {
        if(timing_) {
            timing_->lowerTid=GetCurrentThreadId();
            timing_->lowerBegin=JpegBandTiming::now();
        }
        size_=cap_;
        auto dst=bottom_;
        ok_=(sampling_==TJSAMP_440 && lower_.compress(enc_,src_,w_,pitch_,h_,q_,dst,size_)) ||
            !tjCompress2(enc_,src_,w_,pitch_,h_,TJPF_BGRA,&dst,&size_,sampling_,q_,
                         TJFLAG_FASTDCT|TJFLAG_NOREALLOC);
        if(timing_) timing_->lowerEnd=JpegBandTiming::now();
    }
    void loop() {
        std::unique_lock<std::mutex> lock(mutex_);
        for (;;) {
            changed_.wait(lock,[this]{return job_==Job::Pending || stop_;});
            if (stop_) return;
            job_=Job::Running;
            lock.unlock();
            encodeLower();
            lock.lock();
            job_=Job::Idle;
            changed_.notify_one();
        }
    }
public:
    JpegBands()=default;
    // Configure before the first job. The caller retains timing storage through run().
    void configure(bool assist,JpegBandTiming* timing) noexcept {
        assist_=assist;
        timing_=timing;
    }
    JpegBands(const JpegBands&)=delete;
    JpegBands& operator=(const JpegBands&)=delete;
    ~JpegBands() {
        if(worker_.joinable()) {
            {std::lock_guard<std::mutex> lock(mutex_);stop_=true;}
            changed_.notify_one();
            worker_.join();
        }
        if(enc_) tjDestroy(enc_);
        if(bottom_) tjFree(bottom_);
    }
    // The caller owns the top encoder with restart rows already set, and
    // allocates capacity for the WHOLE image. Always join before releasing src.
    bool run(tjhandle top, unsigned char* out, unsigned long capacity,
             const unsigned char* src,int w,int pitch,int h,int q,int sampling,unsigned long& size) {
        if(disabled_ || h<192 || w<192 || w>2048 || h>2048 ||
           (sampling!=TJSAMP_440 && sampling!=TJSAMP_420) || pitch<4*w) return false;
        const int rows=(h+31)/32, split=rows*16;
        const auto need=tjBufSize(w,h-split,sampling);
        if(!need || need>0x7fffffffu) return false;
        if(!worker_.joinable()) {
            enc_=tjInitCompress();
            if(!enc_){disabled_=true;return false;}
            try {worker_=std::thread(&JpegBands::loop,this);}
            catch (...) {disabled_=true;return false;}
        }
        if(need>cap_) {
            auto buf=tjAlloc(static_cast<int>(need));
            if(!buf){disabled_=true;return false;}
            if(bottom_)tjFree(bottom_);
            bottom_=buf;cap_=need;
        }
        if(tj3Set(enc_,TJPARAM_RESTARTROWS,rows))return false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            src_=src+size_t(split)*pitch;w_=w;pitch_=pitch;h_=h-split;q_=q;sampling_=sampling;
            if(timing_) timing_->dispatch=JpegBandTiming::now();
            job_=Job::Pending;
        }
        changed_.notify_one();
        if(timing_) timing_->upperBegin=JpegBandTiming::now();
        auto dst=out;
        unsigned long len=capacity;
        int rc=(sampling==TJSAMP_440 && upper_.compress(top,src,w,pitch,split,q,dst,len)) ? 0 :
               tjCompress2(top,src,w,pitch,split,TJPF_BGRA,&dst,&len,sampling,q,
                           TJFLAG_FASTDCT|TJFLAG_NOREALLOC);
        if(timing_) timing_->upperEnd=JpegBandTiming::now();
        std::unique_lock<std::mutex> lock(mutex_);
        // A delayed wake has not touched this job yet. Take ownership only
        // under the same mutex used by loop(), never race an active encoder.
        if(assist_ && job_==Job::Pending) {
            job_=Job::Idle;
            lock.unlock();
            encodeLower();
        } else {
            changed_.wait(lock,[this]{return job_==Job::Idle;});
        }
        if(timing_) timing_->joined=JpegBandTiming::now();
        Header a,b;
        const unsigned mcu=sampling==TJSAMP_420?16:8;
        if(rc || !ok_ || len>capacity || !header(out,len,a) || !header(bottom_,size_,b) ||
           a.interval!=((w+mcu-1)/mcu)*rows || a.height!=b.height || a.scan!=b.scan ||
           size_-b.scan>capacity-len || std::memcmp(out,bottom_,a.height) ||
           std::memcmp(out+a.height+2,bottom_+a.height+2,a.scan-a.height-2))return false;
        out[a.height]=static_cast<unsigned char>(h>>8);
        out[a.height+1]=static_cast<unsigned char>(h);
        out[len-1]=0xd0;
        std::memcpy(out+len,bottom_+b.scan,size_-b.scan);
        size=len+size_-static_cast<unsigned long>(b.scan);
        return true;
    }
};
}

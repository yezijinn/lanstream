#pragma once
#include "phone_trial.h"
#include "raw_mouse.h"
#include <sstream>
#include <cmath>
#include <climits>
#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <vector>

namespace automation {
// Phone monotonic -> QPC. Each midpoint is an estimate, not a USB attribution.
class TrialTrace {
    using I=long long;
    using V=json::Value;
    struct Anchor { I ns=0, tick=0, span=LLONG_MAX; };
    struct Entry { I tick; std::string csv; };
    PhoneTrial& phone;
    std::filesystem::path folder;
    I hz, cursor=0, session=0;
    Anchor begin,tail;
    std::ofstream clocks,usb;
    std::vector<std::array<I,10>> rows;
    bool enabled=false;
    static I tick(){ LARGE_INTEGER q;QueryPerformanceCounter(&q);return q.QuadPart; }
    V call(const char* action){
        auto args=PhoneTrial::arg("action",action);args["cursor"]=cursor;
        return phone.call("usb_trace",args);
    }
    Anchor sync(){
        Anchor best;
        for(int i=0;i<12;i++){
            auto q=tick();auto stamp=call("clock").at("ns").asInt();auto end=tick();
            if(!stamp)throw std::runtime_error("missing phone clock");
            clocks<<q<<','<<stamp<<','<<end<<','<<hz<<'\n';
            if(end-q<best.span)best={stamp,q+(end-q)/2,end-q};
        }
        clocks.flush();
        return best;
    }
public:
    TrialTrace(PhoneTrial& p,const std::filesystem::path& dir,I frequency):phone(p),folder(dir),hz(frequency){}
    void start(){
        clocks.open(folder/L"sync.csv");usb.open(folder/L"usb.csv");
        if(!clocks || !usb)throw std::runtime_error("trace file unavailable");
        clocks<<"before,phone_ns,after,hz\n";
        usb<<"seq,kind,start_ns,end_ns,state,dx,dy,offset,written,issued_ns\n";
        begin=sync();
        auto v=call("start");cursor=v.at("cursor").asInt();session=v.at("session").asInt();
        enabled=true;
    }
    void sample(bool last){
        if(!enabled)return;
        auto a=sync();
        if(last)tail=a;
        else if(tail.span==LLONG_MAX && a.span<begin.span)begin=a;
    }
    // Drain outside scored movement. Renew the 600 s session only between rates.
    void drain(bool renew=false){
        if(!enabled)return;
        for(int pages=0;;++pages){
            if(pages>256)throw std::runtime_error("USB trace backlog");
            auto page=call("read");
            if(page.at("session").asInt()!=session || page.at("lost").asInt()!=0 || !page.at("active").asBool())
                throw std::runtime_error("trace interrupted or overrun");
            for(const auto& v:page.at("rows").asArray()){
                std::array<I,10> row{};
                if(v.size()!=row.size())throw std::runtime_error("USB trace schema mismatch");
                for(size_t i=0;i<row.size();i++){
                    row[i]=v[i].asInt();usb<<(i?",":"")<<row[i];
                }
                if(row[0]!=++cursor)throw std::runtime_error("USB sequence gap");
                usb<<'\n';rows.push_back(row);
            }
            if(page.at("cursor").asInt()!=cursor)throw std::runtime_error("USB cursor mismatch");
            if(page.at("rows").size()<128)break;
        }
        usb.flush();
        if(!usb)throw std::runtime_error("USB trace write failed");
        if(renew){
            auto page=call("start");
            if(page.at("session").asInt()!=session || page.at("cursor").asInt()!=cursor)
                throw std::runtime_error("USB changed between rates");
        }
    }
    void finish(RawMouse& mouse){
        if(!enabled)return;
        auto end=sync();
        if(tail.span<end.span)end=tail;
        std::ofstream fit(folder/L"anchors.csv");
        fit<<"ns,qpc,rtt_ticks,hz\n";
        for(auto a:{begin,end})fit<<a.ns<<','<<a.tick<<','<<a.span<<','<<hz<<'\n';
        fit.close();
        if(end.ns<=begin.ns)throw std::runtime_error("phone clock discontinuity");
        drain();
        std::vector<Entry> events;
        auto project=[&](I ns){return begin.tick+static_cast<I>(std::llround(
            static_cast<double>(ns-begin.ns)*(end.tick-begin.tick)/(end.ns-begin.ns)));};
        for(const auto& r:rows){
            std::ostringstream line;
            line<<"usb,"<<r[0]<<','<<r[1]<<','<<(r[4]&31)<<','<<r[5]<<','<<r[6]<<','<<project(r[2])<<','<<r[8];
            events.push_back({project(r[3]),line.str()});
        }
        mouse.visit([&](size_t seq,I at,LONG dx,LONG dy,USHORT buttons){
            std::ostringstream line;
            line<<"hid,"<<seq<<",,"<<buttons<<','<<dx<<','<<dy<<",,";
            events.push_back({at,line.str()});
        });
        std::stable_sort(events.begin(),events.end(),[](const Entry& a,const Entry& b){return a.tick<b.tick;});
        std::ofstream merged(folder/L"aligned.csv");
        merged<<"qpc,source,seq,kind,mask_or_flags,dx,dy,start_qpc,written\n";
        for(const auto& e:events)merged<<e.tick<<','<<e.csv<<'\n';
        merged.close();
        if(!fit || !merged || !usb || !clocks)throw std::runtime_error("trace write failed");
    }
    ~TrialTrace(){if(enabled)try{call("stop");}catch(...){}}
};
}

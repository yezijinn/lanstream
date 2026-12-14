#pragma once
#include "json.h"
#include <algorithm>

namespace automation {
// History is ordered oldest first. Never count a sample from a previous trial.
// Require overlap on subsequent reads, otherwise the phone may have evicted samples.
class SampleWindows {
    using V=json::Value;
    const std::string size,protocol,stage;
    long long cursor;
    bool seen=false;
    double seconds=0;
    static bool integer(const V& n,double high) {
        double v=n.asDouble();
        return n.isNumber() && v>=0 && v<=high && std::floor(v)==v;
    }
public:
    double low=1e9,total=0,worst=0;
    int count=0,invalid=0,gaps=0;
    long long drops=0;
    SampleWindows(int side,bool ndi,long long prior):
        size(std::to_string(side)+"x"+std::to_string(side)),protocol(ndi?"ndi":"udp"),
        stage(ndi?"ndi_decoded_to_result_ms":"fragment_to_result_ms"),cursor(prior){}
    template<class Record>
    void ingest(const V& batch, Record log) {
        const auto& list=batch.at("samples");
        if(!list.isArray())throw std::runtime_error("invalid performance history");
        if(seen && (list.asArray().empty() || list.asArray().front().at("at").asInt()>cursor))++gaps;
        long long previous=0;
        for(const auto& item:list.asArray()){
            if(!integer(item.at("at"),9007199254740991.0))
                throw std::runtime_error("invalid history timestamp");
            const auto at=item.at("at").asInt();
            if(at<=previous)throw std::runtime_error("performance history clock did not advance");
            previous=at;
            if(at<=cursor)continue;
            cursor=at;
            seen=true;
            const double fps=item.at("inferenceFps").asDouble();
            double p95=0;
            for(const auto& m:item.at("metrics").asArray())
                if(m.at("stage").asString()==stage && m.at("p95").isNumber())p95=m.at("p95").asDouble();
            bool ok=item.at("protocol").asString()==protocol && item.at("size").asString()==size
                && item.at("frames").asDouble()==180 && item.at("inferenceFps").isNumber() && fps>0 && std::isfinite(fps)
                && p95>0 && std::isfinite(p95);
            long long missing=0;
            for(auto key:{"missingSequences","encodedOverwrites","decodedOverwrites","rejectedJpeg"}){
                if(!integer(item.at(key),2147483647))ok=false;
                else missing+=item.at(key).asInt();
            }
            if(!ok){++invalid;log("invalid_window",item);continue;}
            drops+=missing;
            worst=std::max(worst,p95);
            low=std::min(low,fps);
            total+=fps;
            seconds+=180.0/fps;
            ++count;
            log("performance",item);
        }
    }
    // Equal frame counts, unequal durations. Preserve the old arithmetic mean separately.
    double sustained() const { return seconds>0 ? 180.0*count/seconds : 0; }
    bool complete(int required) const {return count>=required && !invalid && !gaps;}
    bool passes(int required,int rate) const {return complete(required) && low>=rate*.95;}
};
}

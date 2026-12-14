#pragma once
#include "tracking_metrics.h"
#include <future>
#include <chrono>

namespace automation {
template<class Record,class Wait,class Check>
RateCandidate stabilityTrial(PhoneTrial& t,TargetScene& scene,RawMouse& hid,TrialTrace& trace,int fps,const std::string& percentages,
                    std::ofstream& csv,Record record,Wait wait,Check check,
                    std::map<int,double>& scores,std::map<int,int>& successes) {
    using V=json::Value;
    RateCandidate best;
    auto fresh=[&](int gain,bool curve,int segment,int ms,const V& v, long long latency){
        // A delayed response cannot certify the requested sampling instant.
        // The RPC runs separately; only this thread ever publishes trace events.
        auto age=v.at("frameDetectionAgeMs").asInt(-1);
        bool detected=false;
        for(const auto& box:v.at("detections").asArray())
            if(box.at("category").asInt(-1)==2){detected=true;break;}
        const char* issue=invalidProbe(v.at("receiving").asBool(),
            v.at("inference").asString()=="READY",age,detected);
        if(latency>150)issue="late_snapshot";
        if(!issue)return true;
        V detail=PhoneTrial::arg("reason",issue);
        detail["rpcMs"]=latency;detail["gain"]=gain/100.;detail["curve"]=curve;detail["elapsedMs"]=ms;
        detail["segment"]=segment<0?"fixed":segment?"fast":"slow";
        detail["ageMs"]=age;detail["frameSequence"]=v.at("frameSequence");
        detail["count"]=v.at("frameDetectionCount");
        record("tracking_probe_failed",detail);
        return false;
    };
    auto quiet=[&](size_t start){
        auto m=hid.sum(start);
        check(!m.down && !m.up,"mouse button during stability test");
        return m.moves;
    };
    std::istringstream input(percentages);
    std::vector<int> order;
    for(int value;input>>value;)order.push_back(value);
    check(!order.empty(),"no stability candidates");
    if(fps%2)std::reverse(order.begin(),order.end());
    for(int gain:order){
        t.set("sens",gain/100.);
        check(std::abs(t.read("sens").asDouble()-gain/100.)<.001,"sens differs");
        TrackingMetrics base[2];
        bool eligible=true;
        double total=0,worst=0;
        for(bool curve:{false,true}){
            scene.setMotion("static",0,1);
            t.set("motionCurve",curve);
            check(t.read("motionCurve").asBool(!curve)==curve,"motionCurve differs");
            scene.resetCamera();
            wait(1400);
            size_t still=hid.mark();
            auto fixedAt=std::chrono::steady_clock::now();
            auto snapshot=t.call("stream_snapshot");
            bool fixed=fresh(gain,curve,-1,0,snapshot,std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now()-fixedAt).count());
            wait(800);
            int jitter=quiet(still);
            POINT origin=scene.worldCenter(),ref=scene.screenCenter();
            for(int k=0;k<2;++k){
                bool fast=k==1;
                V row=PhoneTrial::arg("gain",gain/100.);
                row["curve"]=curve;row["fast"]=fast;row["staticMoves"]=jitter;
                row["refX"]=ref.x;row["refY"]=ref.y;
                record("tracking_start",row);
                int stale=0,probes=0,next=0,requestedAt=0;
                using Clock=std::chrono::steady_clock;
                std::future<std::pair<V,long long>> pending;
                long long peakRpc=0;
                auto collect=[&]{
                    auto response=pending.get();
                    peakRpc=std::max(peakRpc,response.second);
                    if(!fresh(gain,curve,k,requestedAt,response.first,response.second))++stale;
                };
                TrackingMetrics m;
                size_t start=hid.mark(),tail=0;
                bool observing=false;
                auto begin=GetTickCount64();
                scene.setMotion("trackStop",44,fast?1.:1./3);
                while(m.duration<3700){
                    wait(5);
                    check(GetTickCount64()-begin<5500,"scene stalled");
                    POINT world,screen;int ms;
                    scene.sampleMotion(world,screen,ms);
                    if(ms<=m.duration)continue;
                    m.sample(ms,world.x-origin.x,screen.x-ref.x,screen.y-ref.y);
                    csv<<fps<<','<<gain<<','<<curve<<','<<fast<<','<<ms<<','
                       <<world.x-origin.x<<','<<screen.x-ref.x<<','<<screen.y-ref.y<<'\n';
                    if(ms>=3200 && !observing){tail=hid.mark();observing=true;}
                    if(pending.valid() && pending.wait_for(std::chrono::milliseconds(0))==std::future_status::ready)
                        collect();
                    if(ms>=next && !pending.valid()){
                        ++probes;requestedAt=ms;next=ms+450;
                        pending=std::async(std::launch::async,[&t,at=Clock::now()]{
                            auto value=t.call("stream_snapshot");
                            auto elapsed=std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-at).count();
                            return std::pair<V,long long>{std::move(value),elapsed};
                        });
                    }
                }
                if(pending.valid())collect();
                row["maxSnapshotMs"]=peakRpc;
                csv.flush();check(csv.good(),"tracking log failed");
                m.finish();
                int moves=quiet(start),late=observing?quiet(tail):-1;
                bool comparable=!curve || m.comparable(base[k]);
                if(!curve)base[k]=m;
                bool valid=fixed && jitter==0 && moves>0 && late==0 && probes>=7 &&
                    stale==0 && comparable && m.qualifies(fast);
                row["fixedFresh"]=fixed;row["moves"]=moves;row["tailMoves"]=late;
                row["mean"]=m.mean;row["p95"]=m.p95;row["overshoot"]=m.overshoot;
                row["vertical"]=m.vertical;row["excess"]=m.excess;row["travel"]=m.travel;
                row["probes"]=probes;row["invalidProbes"]=stale;row["maxGapMs"]=m.maxGap;
                row["samples"]=static_cast<int>(m.errors.size());row["curveOK"]=comparable;
                row["valid"]=valid;row["score"]=m.score();
                record("tracking_result",row);
                total+=m.score();worst=std::max(worst,m.score());eligible&=valid;
            }
        }
        trace.drain();
        V summary=PhoneTrial::arg("gain",gain/100.);
        double cost=.5*(total/4+worst);
        summary["score"]=cost;summary["valid"]=eligible;
        record("tracking_candidate",summary);
        best.consider(gain,cost,eligible);
        if(eligible){scores[gain]+=cost;++successes[gain];}
    }
    return best;
}
}

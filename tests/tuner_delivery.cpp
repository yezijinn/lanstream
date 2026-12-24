// Standalone test. Compile this file alone with MSVC /EHsc /std:c++20 /utf-8.
// No network, real cursor, desktop window or mouse output.
#include "../src/automation/tuner.h"
#include "../src/automation/phone_trial.h"
#include <cassert>
#include <iostream>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <cmath>
using namespace automation;
using V=json::Value;
static ULONGLONG tick;
static bool mockOutput;
static int sent, probes, lease;
static std::string fault;
static Tuner* active;
static TargetScene* sampleScene;
static ULONGLONG phaseStart;
static bool mirror;
static BOOL cursor(POINT* p){
    if(fault=="mixed" || fault=="no_motion" || fault=="jitter" || fault=="replay"){
        sampleScene->setMotion("sample",0,0);
        *p=sampleScene->worldCenter();
        if(fault=="replay" && mirror)p->x=6-p->x;
        if(fault=="jitter")*p={LONG(tick%17),4};
        if(fault=="no_motion")*p={3,4};
        return TRUE;
    }
    *p={fault=="mixed" || fault=="incomplete" ? LONG(tick%17) : 0,0};return TRUE;
}
#define Sleep(ms) (tick+=(ms))
#define GetTickCount64() tick
#define GetCursorPos cursorStub
static BOOL cursorStub(POINT* p){return cursor(p);}
#include "../src/automation/tuner.cpp"
#undef GetCursorPos
#undef GetTickCount64
#undef Sleep

namespace automation {
struct McpClient::Transport {};
McpClient::McpClient()=default;
McpClient::~McpClient()=default;
bool McpClient::connected()const{return true;}
TargetScene::~TargetScene()=default;
bool TargetScene::open(const std::wstring&,std::string*){visible_=true;return true;}
void TargetScene::setMotion(const std::string& name,double,double){
    if(name=="mixed" || name=="mixedMirror"){mirror=name=="mixedMirror";phaseStart=tick;}
    if(name=="sample"){
        sampleMs_=static_cast<int>(tick-phaseStart);
        auto pose=targetPose(mirror?"mixedMirror":"mixed",sampleMs_/1000.,44.,1./6.4);
        stage_=pose.stage; world_={3+LONG(pose.x),4+LONG(pose.y)};return;
    }
    sampleMs_=0;world_={3,4};stage_=name=="mixed"?0:-1;
}
POINT TargetScene::worldCenter()const{return world_;}
void TargetScene::resetCamera(){}
static bool mockMakcu=false;
V McpClient::callJson(const std::string& name,const V& args,std::string* err){
    if(name=="app_status")return V::parse(R"({"model":{"activeId":"test"},"inference":{"running":true},"mouse":{"connected":true,"output":false}})");
    if(name=="mouse_status" && fault=="old")return V::parse(R"({"kind":"kmbox","buttons":0,"buttonStamp":4294967296})");
    if(name=="mouse_status" && mockMakcu)return V::parse(R"({"kind":"makcu","makcuImmediate":true,"buttons":0,"buttonStamp":4294967296,"trialLeaseMs":1000})");
    if(name=="mouse_status")return V::parse(R"({"kind":"kmbox","buttons":0,"buttonStamp":4294967296,"trialLeaseMs":1000})");
    if(name=="config_get")return PhoneTrial::arg("value",false);
    if(name=="config_set"){
        assert(!mockOutput);
        if(probes>=51 && fault=="bad_restore")return PhoneTrial::arg("value",999);
        if(!mockOutput && probes && fault=="restore")*err="restore unavailable";
        if(fault=="mismatch" && args.at("key").asString()=="sens" && args.at("value").isNumber())return PhoneTrial::arg("value",999);
        return args;
    }
    if(name=="mouse_output"){
        mockOutput=args.at("enabled").asBool();
        if(mockOutput)assert(args.at("trialStamp").asInt()==4294967296LL);
        auto reply=PhoneTrial::arg("output",mockOutput);
        if(mockOutput && fault!="no_id")reply["trialId"]=++lease;
        return reply;
    }
    if(name=="stream_snapshot"){
        assert(mockOutput && args.at("trialId").asInt()==lease);
        ++probes;
        if(fault=="cancel")active->requestStop();
        auto v=V::parse(R"({"receiving":true,"inference":"READY","frameDetectionCount":1,"frameDetectionAgeMs":5,"mouseOnline":true,"mouseOutput":true,"mouseButtons":0,"buttonStamp":4294967296,"mouseKind":"kmbox","detectionStream":1,"detectionModel":2})");
        if(mockMakcu)v["mouseKind"]="makcu";
        v["trialRenewed"]=fault!="expiry" || probes!=2;
        v["frameSequence"]=fault=="frozen"?1:probes;
        if(fault=="partial" && probes==2)v["frameDetectionCount"]=0;
        if(fault=="reconnect" && probes==5)v["detectionStream"]=3;
        if(fault=="change" && probes==5)v["detectionModel"]=4;
        if(fault=="tap" && probes==2)v["buttonStamp"]=4294967298LL;
        if(fault=="pressed" && probes==2)v["mouseButtons"]=1;
        if(fault=="disconnect" && probes==2)v["mouseOnline"]=false;
        return v;
    }
    assert(name=="tuning_result_store" && !mockOutput);
    ++sent;
    return PhoneTrial::arg("stored",fault!="offline");
}
}
static void test(std::string mode,std::string expected,int sends,bool stored){
    fault=mode;sent=probes=0;
    McpClient phone;TargetScene scene;scene.open(L"fake");
    Tuner t;active=&t;sampleScene=&scene;
    std::string error;
    if(!t.start(phone,scene,(mode=="replay" || mode=="jitter" || mode=="incomplete" || mode=="mixed" || mode=="no_motion")?"mixed":"drift",800,{},&error))throw std::runtime_error(error);
    while(t.running())std::this_thread::yield();
    t.stop();
    auto status=t.status();
    std::cout<<mode<<" "<<status.at("phase").asString()<<" sends="<<sent<<" stored="<<status.at("storedOnPhone").asBool()<<std::endl;
    if(mode=="mixed"){
        assert(status.at("mirrorOk").asBool() && status.at("mirrorSamples").asInt()==320);
        assert(status.at("durationMs").asInt()==6400);
        const auto& runs=status.at("results").asArray();
        assert(runs.size()==17);
        if(!mockMakcu)for (const auto& candidate:runs)
            assert(candidate.at("score").asDouble()>=status.at("bestScore").asDouble());
        assert(runs[1].at("params").at("outputMax").asInt()==(mockMakcu?8:7));
        assert(runs[2].at("params").at("outputMax").asInt()==(mockMakcu?8:7));
        assert(runs[6].at("params").at("sens").asDouble()==1.2);
        assert(runs[7].at("params").at("outputMax").asInt()==(mockMakcu?7:6));
        assert(runs[8].at("params").at("outputMax").asInt()==(mockMakcu?7:6));
        if(mockMakcu){
            assert(runs[3].at("params").at("sens").asDouble()==1.05);
            assert(runs[7].at("params").at("sens").asDouble()==1.10);
            assert(runs[8].at("params").at("sens").asDouble()==1.15);
            assert(runs[13].at("params").at("kd").asDouble()==.001);
            assert(runs[14].at("params").at("kd").asDouble()==.002);
            // These six trials must not depend on which coarse setting won.
            for(int i=9;i<=14;++i){
                const auto& p=runs[i].at("params");
                assert(p.at("sens").asDouble()==1.10 && p.at("outputMax").asInt()==7);
                assert(p.at("range").asDouble()==.7);
                assert(p.at("kp").asDouble()==(i==9?.72:i==10?.88:.8));
                assert(p.at("ki").asDouble()==(i==11?.005:i==12?.01:0.));
                assert(p.at("kd").asDouble()==(i==13?.001:i==14?.002:0.));
            }
            std::vector<int> order;
            for(int i=0;i<15;++i)order.push_back(i);
            std::stable_sort(order.begin(),order.end(),[&](int i,int j){
                return runs[i].at("score").asDouble()<runs[j].at("score").asDouble();
            });
            assert(status.at("repeatPolicy").asString()=="reference-v2");
            order[1]=order[0]==12?order[1]:order[0];
            order[0]=12;
            auto holds=[&](auto f){
                return std::max(f(runs[order[1]]),f(runs[15]))<=std::max(f(runs[12]),f(runs[16]));
            };
            bool safe=holds([](auto& r){return r.at("p95Error").asDouble();}) &&
                holds([](auto& r){return r.at("overshoot").asDouble();}) &&
                holds([](auto& r){return r.at("scenes").at("fly").at("p95Error").asDouble();}) &&
                holds([](auto& r){return r.at("scenes").at("wall").at("p95Error").asDouble();});
            assert(status.at("repeatMargin").asDouble()==2.66);
            assert(runs[12].at("flyTail").isNumber() && runs[12].at("wallTail").isNumber());
            auto sum=[&](int i){return runs[order[i]].at("p95Error").asDouble()+runs[16-i].at("p95Error").asDouble();};
            safe=safe && sum(1)<=sum(0) &&
                runs[order[1]].at("score").asDouble()<runs[12].at("score").asDouble() &&
                runs[15].at("score").asDouble()<runs[16].at("score").asDouble();
            double winner=1e9;
            int chosen=-1;
            for(int i:{0,1}){
                auto& a=runs[order[i]];
                auto& b=runs[16-i];
                assert(a.at("params").dump()==b.at("params").dump());
                double x=a.at("score").asDouble(),y=b.at("score").asDouble();
                double cost=.65*std::max(x,y)+.35*std::min(x,y);
                assert(a.at("repeatScore").asDouble()==cost && b.at("repeatScore").asDouble()==cost);
                if(!i || (cost+2.66<winner && safe)){winner=cost;chosen=x>=y?order[i]:16-i;}
            }
            assert(status.at("bestRepeatScore").asDouble()==winner);
            assert(status.at("best").dump()==runs[chosen].at("params").dump());
            assert(status.at("bestScore").asDouble()==runs[chosen].at("score").asDouble());
            assert(status.at("mirrorWallP95").isNumber() && status.at("mirrorFlyP95").isNumber());
        }
        for(auto& run:runs)for(auto key:stages)
            assert(run.at("scenes").at(std::string(key)).at("samples").asInt()==(mockMakcu?160:40));
    }
    if(mode=="normal"){
        assert(status.at("progress").asInt()==17 && status.at("total").asInt()==17);
        const auto all=status.at("results").dump();
        assert(all.find("0.005")!=std::string::npos && all.find("0.024")!=std::string::npos);
    }
    assert(!mockOutput && sent==sends && status.at("phase").asString()==expected);
    assert(status.at("storedOnPhone").asBool()==stored && !status.at("applied").asBool());
    assert(status.at("recommendationReady").asBool()==(expected=="done"));
}
int main(){
    test("incomplete","failed",0,false);
    test("mixed","done",1,true);
    mockMakcu=true;
    test("mixed","done",1,true);
    mockMakcu=false;
    test("no_motion","failed",0,false);
    test("frozen","failed",0,false);
    test("old","failed",0,false);
    test("no_id","failed",0,false);
    test("expiry","failed",0,false);
    test("tap","failed",0,false);
    test("jitter","partial",0,false);
    test("replay","partial",0,false);
    test("pressed","failed",0,false);
    test("disconnect","failed",0,false);
    test("change","partial",0,false);
    test("reconnect","partial",0,false);
    test("normal","done",1,true);
    test("offline","done",1,false);
    test("partial","partial",0,false);
    test("cancel","stopped",0,false);
    test("bad_restore","failed",0,false);
    test("restore","failed",0,false);
    test("mismatch","failed",0,false);
}

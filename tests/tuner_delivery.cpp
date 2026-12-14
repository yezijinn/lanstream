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
static bool output;
static int sent, probes;
static std::string fault;
static Tuner* active;
static BOOL cursor(POINT* p){ *p={0,0};return TRUE; }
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
void TargetScene::setMotion(const std::string&,double,double){}
POINT TargetScene::worldCenter()const{return {3,4};}
void TargetScene::resetCamera(){}
V McpClient::callJson(const std::string& name,const V& args,std::string* err){
    if(name=="app_status")return V::parse(R"({"model":{"activeId":"test"},"inference":{"running":true},"mouse":{"connected":true,"output":false}})");
    if(name=="mouse_status")return PhoneTrial::arg("kind","kmbox");
    if(name=="config_get")return PhoneTrial::arg("value",false);
    if(name=="config_set"){
        if(!output && probes && fault=="restore")*err="restore unavailable";
        if(output && fault=="mismatch")return PhoneTrial::arg("value",999);
        return args;
    }
    if(name=="mouse_output"){output=args.at("enabled").asBool();return PhoneTrial::arg("output",output);}
    if(name=="stream_snapshot"){
        ++probes;
        if(fault=="cancel")active->requestStop();
        if(fault=="partial" && probes==2)return V::object();
        return V::parse(R"({"receiving":true,"inference":"READY","frameDetectionCount":1,"frameDetectionAgeMs":5})");
    }
    assert(name=="tuning_result_store" && !output);
    ++sent;
    return PhoneTrial::arg("stored",fault!="offline");
}
}
static void test(std::string mode,std::string expected,int sends,bool stored){
    fault=mode;sent=probes=0;
    McpClient phone;TargetScene scene;scene.open(L"fake");
    Tuner t;active=&t;
    std::string error;
    if(!t.start(phone,scene,"drift",800,{},&error))throw std::runtime_error(error);
    while(t.running())std::this_thread::yield();
    t.stop();
    auto status=t.status();
    std::cout<<mode<<" "<<status.at("phase").asString()<<" sends="<<sent<<" stored="<<status.at("storedOnPhone").asBool()<<std::endl;
    assert(!output && sent==sends && status.at("phase").asString()==expected);
    assert(status.at("storedOnPhone").asBool()==stored && !status.at("applied").asBool());
    assert(status.at("recommendationReady").asBool()==(expected=="done"));
}
int main(){
    test("normal","done",1,true);
    test("offline","done",1,false);
    test("partial","partial",0,false);
    test("cancel","stopped",0,false);
    test("restore","failed",0,false);
    test("mismatch","failed",0,false);
}

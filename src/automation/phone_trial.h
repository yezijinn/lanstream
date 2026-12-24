#pragma once
#include "mcp_client.h"
#include <stdexcept>
#include <chrono>
#include <cmath>
#include <thread>

namespace automation {
// Only change explicitly selected settings. Do not copy secrets into reports.
struct PhoneTrial {
    using V = json::Value;
    McpClient& phone;
    std::map<std::string,V> original;
    V display;
    bool output=false, stream=false, stats=false;
    explicit PhoneTrial(McpClient& p): phone(p) {}
    static V arg(const std::string& key,V value) {
        V args=V::object(); args[key]=value; return args;
    }
    V call(const std::string& name,V args=V::object()) {
        std::string error;
        auto reply=phone.callJson(name,args,&error);
        if(error.empty()) error=reply.at("error").asString();
        if(!error.empty() || reply.isNull()) throw std::runtime_error(name+" "+error);
        return reply;
    }
    bool storeRecommendation(const V& report) noexcept {
        try {
            return call("tuning_result_store",arg("payload",report.dump())).at("stored").asBool();
        } catch(...) { return false; }
    }
    V read(const std::string& key) { return call("config_get",arg("key",key)).at("value"); }
    bool verifySettings=false, temporaryTune=false;
    void write(const V& args) {
        const auto reply=call("config_set",args);
        if(!verifySettings)return;
        const auto& expected=args.at("value");
        const auto& actual=reply.at("value");
        if(!expected.isNull() && (expected.isNumber() && actual.isNumber()
            ? std::abs(expected.asDouble()-actual.asDouble())<=1e-5
            : expected.dump()==actual.dump()))return;
        throw std::runtime_error("setting not confirmed: "+args.at("key").asString());
    }
    void set(const std::string& key,V value,bool temporaryField=false) {
        if(!original.count(key)) original[key]=read(key);
        V args=arg("key",key); args["value"]=value;
        if(temporaryTune || temporaryField)args["temporaryTune"]=true;
        write(args);
    }
    long long startGuarded(long long stamp) {
        auto args=arg("enabled",true);
        args["trialStamp"]=stamp;
        output=true;
        auto reply=call("mouse_output",args);
        auto id=reply.at("trialId").asInt();
        if(id<=0 || !reply.at("output").asBool())
            throw std::runtime_error("trial refused, check mouse buttons and connection");
        return id;
    }
    void enable(bool on) {
        if(on) output=true;
        if(call("mouse_output",arg("enabled",on)).at("output").asBool(!on)!=on)
            throw std::runtime_error("mouse_output rejected");
        output=on;
    }
    // A successful model_select response means queued, not committed.
    V settledStatus() {
        for(int i=0;i<100;++i){
            auto status=call("app_status");
            if(status.at("inference").at("state").asString()!="MANAGING_MODELS")return status;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        throw std::runtime_error("model switch timeout");
    }
    V selectIdle(const std::string& expected,const std::string& next) {
        auto status=settledStatus();
        auto current=status.at("model").at("activeId").asString();
        if(current==next)return status;
        if(current!=expected)throw std::runtime_error("phone model changed independently");
        if(status.at("stream").at("receiving").asBool(true) ||
           status.at("inference").at("running").asBool(true) ||
           status.at("mouse").at("output").asBool(true))
            throw std::runtime_error("model switch requires idle phone");
        call("model_select",arg("id",next));
        status=settledStatus();
        if(status.at("model").at("activeId").asString()!=next ||
           status.at("inference").at("state").asString()!="IDLE")
            throw std::runtime_error("model selection not confirmed");
        return status;
    }
    bool restore() noexcept {
        if(output) try {enable(false);} catch(...) {
            if(verifySettings)return false;
        }
        if(stream) try {call("stream_stop"); stream=false;} catch(...) {}
        if(!display.isNull()) try {call("display_set",display);display=V();} catch(...) {}
        if(stats) try {call("performance_set_enabled",arg("enabled",false));stats=false;} catch(...) {}
        for(auto it=original.begin();it!=original.end();) {
            try {
                V args=arg("key",it->first); args["value"]=it->second;
                write(args);
                it=original.erase(it);
            } catch(...) { ++it; }
        }
        return display.isNull() && !stats && !output && !stream && original.empty();
    }
    ~PhoneTrial(){restore();}
};
}

#pragma once
#include "performance_matrix.h"
#include "automation.h"

namespace automation {
// The listener serializes requests. Workers publish snapshots without holding
// this lock across phone RPC, sender shutdown or cancellation.
class DesktopJobs {
    using V=json::Value;
    std::atomic<bool> testing{false}, cancel{false}, sending{false};
    std::thread worker;
    std::mutex mutex,launch;
    V result=V::object();
    EngineProcess sender;
    std::wstring config;
    Automation& app;
    static V fail(const std::string& s){
        V v=PhoneTrial::arg("ok",false);v["error"]=s;return v;
    }
    static int integer(const V& args,const char* key,int def,int lo,int hi){
        if(!args.contains(key))return def;
        auto& v=args.at(key);
        double d=v.asDouble();
        if(!v.isNumber() || !(d>=lo && d<=hi) || std::floor(d)!=d)
            throw std::runtime_error(std::string("invalid ")+key);
        return static_cast<int>(d);
    }
    IniStore settings(){
        IniStore ini;AppError error;
        if(!ini.load(config,error))throw std::runtime_error("save local configuration first");
        return ini;
    }
    std::atomic<bool> sendingRestart{false};
    std::atomic<int> sendingPayload{1200};
    std::atomic<bool> sendingNdi{false}, sendingDetail{false};
    V senderStatus(){
        bool live=sender.running();
        sending=live;
        V v=PhoneTrial::arg("running",live);
        if(live && !sendingNdi){v["jpegDetail"]=sendingDetail.load();v["dxjpPayload"]=sendingPayload.load();v["jpegRestart"]=sendingRestart.load();}
        if(live){v["protocol"]=sendingNdi?"ndi":"udp";sender.refreshLog();v["fps"]=sender.fps();v["pid"]=static_cast<int>(sender.pid());}
        v["log"]=wideToUtf8(sender.logPath());
        return v;
    }
    V startSender(const V& args){
        std::lock_guard<std::mutex> guard(launch);
        if(sending) senderStatus();
        if(active())return fail("job active");
        auto ini=settings();
        auto protocol=args.contains("protocol")?args.at("protocol").asString():"udp";
        if(protocol!="udp" && protocol!="ndi")return fail("bad protocol");
        if(args.contains("jpegRestart")){
            if(protocol!="udp" || !args.at("jpegRestart").isBool())return fail("jpegRestart requires UDP and boolean");
            ini.set("Sender","jpeg_restart",args.at("jpegRestart").asBool()?"1":"0");
        }
        if(args.contains("dxjpPayload")){
            const auto& size=args.at("dxjpPayload");
            if(protocol!="udp" || !size.isNumber() || (size.asDouble()!=1200 && size.asDouble()!=1400))
                return fail("dxjpPayload requires UDP and 1200 or 1400");
            ini.set("Sender","dxjp_payload",size.asDouble()==1400?"1400":"1200");
        }
        bool ndi=protocol=="ndi";
        if(args.contains("jpegDetail") && (!args.at("jpegDetail").isBool() || ndi))
            return fail("jpegDetail requires UDP and a boolean value");
        bool detail=!ndi && args.at("jpegDetail").asBool(ini.get("Sender","jpeg_detail","0")=="1");
        auto host=ini.get("Automation","phone_host",ini.get("Sender","target_ip"));
        IN_ADDR ip{};
        if(!ndi && InetPtonA(AF_INET,host.c_str(),&ip)!=1)return fail("configure phone IPv4 locally");
        int port=integer(args,"port",std::stoi(ini.get("Sender","port","12345")),1,65535);
        if(port<1 || port>65535)return fail("invalid saved port");
        int fps=args.contains("fps")?integer(args,"fps",0,1,240):std::min(240,assessmentRefresh(ini));
        if(args.contains("gpuFlush") && !args.at("gpuFlush").isBool()) return fail("gpuFlush must be boolean");
        if(args.contains("gpuBoost") && !args.at("gpuBoost").isBool())return fail("gpuBoost must be boolean");
        bool boost=args.at("gpuBoost").asBool(ini.get("Sender","gpu_boost","0")=="1");
        bool flush=args.at("gpuFlush").asBool(ini.get("Sender","gpu_flush","0")=="1");
        int quality=integer(args,"quality",88,70,100);
        int crop=integer(args,"crop",0,32,4096);
        if(!crop || (!ndi && !args.contains("port"))){
            McpClient phone;std::string error;
            if(!phone.connect(host,std::stoi(ini.get("Automation","phone_port","8765")),
                              ini.get("Automation","phone_token"),&error))return fail("phone MCP unavailable; specify crop and port");
            PhoneTrial trial(phone);
            if(!args.contains("port"))port=static_cast<int>(trial.read("port").asInt());
            if(port<1 || port>65535)return fail("invalid phone port");
            auto current=trial.call("app_status");
            auto model=trial.call("model_inspect",PhoneTrial::arg("id",current.at("model").at("activeId")));
            const auto& input=model.at("inputs")[0];
            const auto& shape=input.at("shape");
            if(shape.size()!=4 || shape[0].asInt()!=1 || shape[3].asInt()!=3 ||
               shape[1].asInt()!=shape[2].asInt() || shape[1].asInt()<32 || shape[1].asInt()>4096 ||
               input.at("type").asString()!="INT8")return fail("square NHWC INT8 model required");
            if(crop && crop!=shape[1].asInt())return fail("crop differs from phone model");
            crop=static_cast<int>(shape[1].asInt());
        }
        if(args.contains("traceInput") && !args.at("traceInput").isBool())return fail("traceInput must be boolean");
        const bool traceInput=args.at("traceInput").asBool(false);
        auto path=fs::path(exeDir())/L"logs"/L"mcp-sender.ini";
        fs::create_directories(path.parent_path());
        std::ofstream out(path);
        out<<"[Sender]\njpeg_detail="<<int(detail)<<"\ngpu_boost="<<int(boost)<<"\ngpu_flush="<<int(flush)<<"\nndi="<<(ndi?1:0)<<"\nprotocol=udp\nudp_dxjp=1\nudp_raw=0\ndxjp_payload="
            <<(ini.get("Sender","dxjp_payload")=="1400"?1400:1200)
            <<"\ntarget_ip="<<host<<"\nport="<<port<<"\ncrop="<<crop<<"\nquality="<<quality<<"\nfps="<<fps<<"\n";
        const bool restart=!ndi && ini.get("Sender","jpeg_restart","0")=="1";
        out<<"jpeg_restart="<<int(restart)<<"\n";
        if(traceInput)out<<"capture_trace=1\ntrace_fingerprint=1\n";
        out.close();AppError err;
        if(!out || !sender.start(L"sender",path.wstring(),err))return fail("sender start failed");
        sendingNdi=ndi;
        sendingRestart=restart;
        sendingDetail=detail;
        sendingPayload=ini.get("Sender","dxjp_payload")=="1400"?1400:1200;
        sending=true;
        Sleep(200);
        auto v=senderStatus();v["gpuBoost"]=boost;v["ok"]=v.at("running").asBool();
        if(traceInput)v["traceFile"]=wideToUtf8(path.wstring()+L".capture.csv");
        v["targetFps"]=fps;v["crop"]=crop;if(ndi)v["source"]="LanStream";else {v["port"]=port;v["quality"]=quality;}
        return v;
    }
    V stopTest(const char* origin,const V& args=V::object()){
        std::lock_guard<std::mutex> lock(mutex);
        if(args.contains("jobId") && (!args.at("jobId").isString() || args.at("jobId").asString().empty() ||
           args.at("jobId").asString()!=result.at("jobId").asString()))
            return fail("jobId mismatch");
        if(testing && !cancel){
            result["stopRequestedBy"]=origin;
            cancel=true;
        }
        return snapshotLocked();
    }
    V status(){
        std::lock_guard<std::mutex> lock(mutex);
        return snapshotLocked();
    }
    V snapshotLocked(){
        V v=result;v["running"]=testing.load();v["cancelling"]=testing && cancel;
        return v;
    }
    V startTest(const V& args){
        std::lock_guard<std::mutex> guard(launch);
        if(sending) senderStatus();
        if(active() || app.calibrating() || app.tuning() || app.targetVisible())return fail("job active");
        auto mode=args.at("mode").asString();
        if(mode!="loop" && mode!="release" && mode!="calibrate" && mode!="tune" &&
           mode!="assess" && mode!="scheduler" && mode!="capacity" && mode!="modes" && mode!="throughput" && mode!="matrix")return fail("unknown mode");
        std::vector<int> rates;
        if(args.contains("rates")){
            auto& values=args.at("rates").asArray();
            if(values.empty() || values.size()>8 || mode=="calibrate")return fail("invalid rates");
            for(auto& rate:values){
                int f=integer(PhoneTrial::arg("fps",rate),"fps",0,30,240);
                if(std::find(rates.begin(),rates.end(),f)!=rates.end())return fail("duplicate rate");
                rates.push_back(f);
            }
        }
        auto ini=settings();
        if(mode=="scheduler" && !args.at("compareRoot").asBool())return fail("scheduler requires compareRoot=true");
        if(mode=="scheduler" || mode=="assess"){
            if(args.contains("displayHz"))ini.set("Automation","display_hz",std::to_string(integer(args,"displayHz",0,24,1000)));
            if(args.contains("qualityFloor"))ini.set("Automation","quality_floor",std::to_string(integer(args,"qualityFloor",70,70,88)));
            if(args.contains("compareRoot") && !args.at("compareRoot").isBool())return fail("invalid compareRoot");
            if(args.contains("seconds"))ini.set("Automation","assessment_seconds",std::to_string(integer(args,"seconds",300,180,3600)));
            if(args.contains("compareRoot"))ini.set("Automation","compare_root",args.at("compareRoot").asBool()?"1":"0");
            if(args.contains("referenceFps"))ini.set("Automation","reference_fps",std::to_string(integer(args,"referenceFps",165,60,240)));
            if(mode=="assess" && !rates.empty())return fail("assess uses automatic rates");
        }
        auto protocol=args.contains("protocol")?args.at("protocol").asString():"udp";
        if(protocol!="udp" && protocol!="ndi")return fail("bad protocol");
        if(args.contains("jpegRestart")){
            if(protocol!="udp" || !args.at("jpegRestart").isBool())return fail("jpegRestart requires UDP and boolean");
            ini.set("Sender","jpeg_restart",args.at("jpegRestart").asBool()?"1":"0");
        }
        if(args.contains("dxjpPayload")){
            const auto& size=args.at("dxjpPayload");
            if(protocol!="udp" || !size.isNumber() || (size.asDouble()!=1200 && size.asDouble()!=1400))
                return fail("dxjpPayload requires UDP and 1200 or 1400");
            ini.set("Sender","dxjp_payload",size.asDouble()==1400?"1400":"1200");
        }
        if(protocol=="ndi" && mode!="throughput" && mode!="modes")return fail("NDI: use throughput or modes");
        if(args.contains("verifyInput") && (!args.at("verifyInput").isBool() || mode!="throughput" ||
            (args.at("verifyInput").asBool() && !args.at("captureTrace").asBool())))
            return fail("verifyInput requires throughput, boolean and captureTrace=true");
        ini.set("Automation","bench_verify_input",args.at("verifyInput").asBool()?"1":"0");
        if(args.contains("modelId") && ((mode!="throughput" && mode!="tune") || !args.at("modelId").isString() ||
           args.at("modelId").asString().empty() || args.at("modelId").asString().size()>128))
            return fail("modelId requires throughput or tune and a nonempty local model id");
        if(args.contains("stability") && (mode!="tune" || !args.at("stability").isBool()))
            return fail("stability requires tune and a boolean");
        std::string gains;
        if(args.contains("gainPercent")){
            const auto& values=args.at("gainPercent").asArray();
            if(!args.at("stability").asBool() || values.empty() || values.size()>8)
                return fail("gainPercent requires stability=true and 1..8 percentages");
            std::vector<int> unique;
            for(const auto& v:values){
                int gain=integer(PhoneTrial::arg("gain",v),"gain",0,20,160);
                if(std::find(unique.begin(),unique.end(),gain)!=unique.end())return fail("duplicate gain");
                unique.push_back(gain);
                gains+=std::to_string(gain)+" ";
            }
        }
        ini.set("Automation","bench_gains",gains.empty()?"40 60 80 100":gains);
        if(args.contains("curveSoftness") && (!args.at("stability").asBool() ||
           !args.at("curveSoftness").isNumber() || args.at("curveSoftness").asDouble()<0 ||
           args.at("curveSoftness").asDouble()>.8))return fail("curveSoftness requires stability=true and 0..0.8");
        ini.set("Automation","bench_curve_softness",args.contains("curveSoftness")?std::to_string(args.at("curveSoftness").asDouble()):"inherit");
        if(args.contains("curveBend") && (!args.at("stability").asBool() ||
           !args.at("curveBend").isNumber() || std::abs(args.at("curveBend").asDouble())>.25))
            return fail("curveBend requires stability=true and -0.25..0.25");
        ini.set("Automation","bench_curve_bend",args.contains("curveBend")?std::to_string(args.at("curveBend").asDouble()):"inherit");
        ini.set("Automation","bench_stability",args.at("stability").asBool()?"1":"0");
        if(args.contains("requireZeroDrops") && (mode!="throughput" || !args.at("requireZeroDrops").isBool()))
            return fail("requireZeroDrops requires throughput and a boolean");
        ini.set("Automation","bench_model_id",args.at("modelId").asString());
        ini.set("Automation","bench_zero_drops",args.at("requireZeroDrops").asBool()?"1":"0");
        if(args.contains("fastWake") && (mode!="throughput" || !args.at("fastWake").isBool()))
            return fail("fastWake requires throughput and a boolean");
        ini.set("Automation","bench_fast_wake",args.contains("fastWake")?(args.at("fastWake").asBool()?"1":"0"):"inherit");
        if(args.contains("captureTrace") && (mode!="throughput" || !args.at("captureTrace").isBool()))
            return fail("captureTrace requires throughput and a boolean");
        ini.set("Automation","bench_capture_trace",args.at("captureTrace").asBool()?"1":"0");
        int seconds=integer(args,"sampleSeconds",60,10,180);
        if(args.contains("rootLowLatency") && ((mode!="throughput" && mode!="matrix") || !args.at("rootLowLatency").isBool()))
            return fail("rootLowLatency requires throughput or matrix and a boolean");
        if(args.contains("rootFloor") && (!args.at("rootFloor").isBool() || !args.at("rootLowLatency").asBool()))
            return fail("rootFloor requires rootLowLatency=true and a boolean");
        ini.set("Automation","bench_floor",args.contains("rootFloor") ? (args.at("rootFloor").asBool()?"1":"0") : "phone");
        ini.set("Automation","bench_root",args.contains("rootLowLatency") && args.at("rootLowLatency").asBool()?"1":"0");
        if(args.contains("gpuBoost")){
            if(!args.at("gpuBoost").isBool())return fail("gpuBoost must be boolean");
            ini.set("Sender","gpu_boost",args.at("gpuBoost").asBool()?"1":"0");
        }
        if(args.contains("jpegDetail")){
            if(!args.at("jpegDetail").isBool() || protocol!="udp" || mode=="calibrate")
                return fail("jpegDetail requires a UDP image test and a boolean value");
            ini.set("Sender","jpeg_detail",args.at("jpegDetail").asBool()?"1":"0");
        }
        if(args.contains("gpuFlush")){
            if(!args.at("gpuFlush").isBool())return fail("gpuFlush must be boolean");
            ini.set("Sender","gpu_flush",args.at("gpuFlush").asBool()?"1":"0");
        }
        if(mode=="matrix" && args.contains("quality"))return fail("matrix requires qualities, not quality");
        if(mode!="matrix" && (args.contains("qualities") || args.contains("modelIds")))return fail("matrix arguments only");
        ini.set("Automation","bench_quality",std::to_string(integer(args,"quality",88,70,100)));
        ini.set("Automation","bench_protocol",protocol);
        ini.set("Automation","bench_sample",std::to_string(seconds));
        if(args.contains("udpPolicy")){
            auto policy=args.at("udpPolicy").asString();
            if(policy!="auto" && policy!="system" && policy!="fast")return fail("bad udpPolicy");
            ini.set("Automation","udp_policy",policy);
        }
        if(worker.joinable())worker.join();
        {
            std::lock_guard<std::mutex> lock(mutex);
            LARGE_INTEGER now; QueryPerformanceCounter(&now);
            cancel=false;
            result=PhoneTrial::arg("mode",mode);result["events"]=V::array();
            result["jobId"]=std::to_string(GetCurrentProcessId())+"-"+std::to_string(now.QuadPart);
            testing=true;
        }
        try {
            worker=std::thread([this,mode,ini,rates,args](){
                int code=2;
                try{
                    if(mode=="matrix"){
                        code=matrix::run(ini,args,rates,cancel,[this](const std::wstring& s){app.log(s);},
                            [this](const V& v){
                                std::lock_guard<std::mutex> lock(mutex);
                                result["last"]=v;
                                if(v.at("phase").asString()!="matrix_progress"){
                                    auto& events=result["events"].asArray();
                                    if(events.size()>=96)events.erase(events.begin());
                                    events.push_back(v);
                                }
                                if(v.at("phase").asString()=="matrix_row")app.log(
                                  L"实测 "+std::to_wstring(v.at("mean").asDouble()).substr(0,6)+L" FPS");
                            });
                    }else code=benchmark(ini,mode,[this](const std::wstring& line){app.log(line);},&cancel,rates,
                        [this](const V& event){
                            std::lock_guard<std::mutex> lock(mutex);
                            result["last"]=event;
                            const auto& phase=event.at("phase").asString();
                            if(phase=="restore" || phase=="error")result["restored"]=event.at("restored");
                            if(phase=="tracking_rate_candidate")result["rateCandidates"].push_back(event);
                            if(phase=="trial_verdict")result["verdicts"].push_back(event);
                            if(phase=="performance" && event.contains("display")){
                            auto key=std::to_string(event.at("fps").asInt())+event.at("display").asString();
                            auto& group=result["modes"][key];
                            auto n=group.at("windows").asInt();
                            auto mean=[&](const std::string& field,double x){
                                group[field]=(group.at(field).asDouble()*n+x)/(n+1);
                            };
                            mean("inferenceFps",event.at("inferenceFps").asDouble());
                            for(const auto& metric:event.at("metrics").asArray())
                                mean(metric.at("stage").asString(),metric.at("mean").asDouble());
                            group["windows"]=n+1;
                        }
                        if(phase!="performance" && phase!="snapshot")result["events"].push_back(event);
                        });
                }catch(const std::exception& e){
                    std::lock_guard<std::mutex> lock(mutex);result["error"]=e.what();
                }
                std::lock_guard<std::mutex> lock(mutex);
                result["exitCode"]=code;result["passed"]=code==0;testing=false;
            });
        }catch(...){testing=false;throw;}
        return status();
    }
public:
    V matrixFromGui(){
        auto args=PhoneTrial::arg("mode","matrix");
        args["sampleSeconds"]=12;
        return startTest(args);
    }
    void cancelFromGui(){stopTest("gui");}
    V testFromGui(const std::string& mode){
        auto args=PhoneTrial::arg("mode",mode);
        if(mode=="tune")args["stability"]=true;
        return startTest(args);
    }
    bool testRunning()const{return testing;}
    explicit DesktopJobs(Automation& owner):app(owner){}
    bool active()const{return testing || sending;}
    std::atomic<bool> manual{false};
    void close(){
        stopTest("shutdown");if(worker.joinable())worker.join();
        AppError err;sender.stop(err);sending=false;
    }
    void install(const std::wstring& path){
        config=path;
        app.stopJobs=[this]{close();};
        app.registerJobs=[this](McpServer& server,std::vector<McpToolSpec>& specs){
            config=guiConfigPath();
            server.blocked=[this](const std::string& name){
                if(name.rfind("pc_sender_",0)==0 || name.rfind("pc_bench_",0)==0)
                    return manual && name.find("_start")!=std::string::npos;
                return testing && name!="pc_status" && name!="pc_logs" && name!="pc_mouse_status";
            };
            auto add=[&](std::string name,std::string desc,McpServer::Handler handler,std::string fields="{}"){
                V schema=PhoneTrial::arg("type","object");
                schema["properties"]=V::parse(fields);
                schema["additionalProperties"]=false;
                if(name=="pc_bench_start"){schema["required"]=V::array();schema["required"].push_back("mode");}
                specs.push_back({name,desc,schema});
                server.setHandler(name,[handler,schema](const V& a){
                    for(const auto& field:a.asObject())
                        if(!schema.at("properties").contains(field.first))return fail("unknown argument");
                    return handler(a);
                });
            };
            add("pc_sender_start","Send DXJP to saved phone or publish NDI LanStream on LAN (protocol=ndi). Defaults to phone model/UDP port, JPEG 88 and display Hz (max 240). Provide crop and port for offline use.",
                [this](const V& a){return startSender(a);},
                R"({"traceInput":{"type":"boolean"},"protocol":{"type":"string","enum":["udp","ndi"]},"jpegRestart":{"type":"boolean"},"dxjpPayload":{"type":"integer","enum":[1200,1400]},"jpegDetail":{"type":"boolean"},"gpuFlush":{"type":"boolean"},"gpuBoost":{"type":"boolean"},"fps":{"type":"integer","minimum":1,"maximum":240},"port":{"type":"integer"},"quality":{"type":"integer","minimum":70,"maximum":100},"crop":{"type":"integer"}})");
            add("pc_sender_status","MCP sender process, rate and log.",[this](const V&){return senderStatus();});
            add("pc_sender_stop","Stop MCP sender only.",[this](const V&){
                AppError err;if(!sender.stop(err))return fail("stop failed");return senderStatus();});
            add("pc_bench_start","tune stability=true moves the mouse to compare slow/fast, stop and motionCurve on/off; gainPercent=100 means 1x, optional curveSoftness and curveBend; no automatic write. throughput/tune: optional modelId temporarily switches local model and restores it. requireZeroDrops rejects any observed window drops. matrix sweeps local models x qualities x rates on UDP, restores selection. scheduler (requires compareRoot=true), assess, modes, capacity, throughput do not move mouse. Poll status.",
                [this](const V& a){return startTest(a);},
                R"({"protocol":{"type":"string","enum":["udp","ndi"]},"jpegRestart":{"type":"boolean"},"dxjpPayload":{"type":"integer","enum":[1200,1400]},"modelId":{"type":"string","minLength":1,"maxLength":128},"gainPercent":{"type":"array","minItems":1,"maxItems":8,"uniqueItems":true,"items":{"type":"integer","minimum":20,"maximum":160}},"stability":{"type":"boolean"},"curveSoftness":{"type":"number","minimum":0,"maximum":0.8},"curveBend":{"type":"number","minimum":-0.25,"maximum":0.25},"requireZeroDrops":{"type":"boolean"},"fastWake":{"type":"boolean"},"captureTrace":{"type":"boolean"},"verifyInput":{"type":"boolean"},"jpegDetail":{"type":"boolean"},"gpuFlush":{"type":"boolean"},"gpuBoost":{"type":"boolean"},"quality":{"type":"integer","minimum":70,"maximum":100},"rootLowLatency":{"type":"boolean"},"rootFloor":{"type":"boolean"},"sampleSeconds":{"type":"integer","minimum":10,"maximum":180},"modelIds":{"type":"array","items":{"type":"string"}},"qualities":{"type":"array","items":{"type":"integer","minimum":70,"maximum":100}},"mode":{"type":"string","enum":["matrix","calibrate","loop","release","tune","throughput","modes","capacity","assess","scheduler"]},"displayHz":{"type":"integer","minimum":24,"maximum":1000},"qualityFloor":{"type":"integer","minimum":70,"maximum":88},"seconds":{"type":"integer","minimum":180,"maximum":3600},"compareRoot":{"type":"boolean"},"referenceFps":{"type":"integer","minimum":60,"maximum":240},"udpPolicy":{"type":"string","enum":["auto","system","fast"]},"rates":{"type":"array","items":{"type":"integer","minimum":30,"maximum":240},"maxItems":8}})");
            add("pc_bench_status","Progress, events, rateCandidates after restoration and final passed flag. Single-rate candidates are not an all-rate recommendation.",[this](const V&){return status();});
            add("pc_bench_stop","Cancel current test, optional string jobId prevents stale stops. Poll until restored.",[this](const V& args){return stopTest("mcp",args);},R"({"jobId":{"type":"string","minLength":1}})");
        };
    }
};
}

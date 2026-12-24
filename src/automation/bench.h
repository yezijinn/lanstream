#pragma once
#include "raw_mouse.h"
#include "bench_category.h"
#include "sample_windows.h"
#include "trial_trace.h"
#include "assessment.h"
#include "phone_trial.h"
#include "capture_report.h"
#include "target_scene.h"
#include "tuner.h"
#include "stability_trial.h"
#include "tracking_hint.h"
#include "pointer_settings.h"
#include <functional>
#include <cmath>

namespace automation {
namespace fs=std::filesystem;
using Notice=std::function<void(const std::wstring&)>;
inline int benchmark(const IniStore& ini,const std::string& mode,Notice notice,const std::atomic<bool>* cancel=nullptr,
                     std::vector<int> rates={},std::function<void(const json::Value&)> observe={}) {
    using V=json::Value;
    const auto folder=fs::path(exeDir())/L"logs"/(L"trial-"+std::to_wstring(GetTickCount64()));
    fs::create_directories(folder);
    std::ofstream events(folder/L"timeline.jsonl");
    if(!events){notice(L"无法写入联调日志");return 2;}
    LARGE_INTEGER hz; QueryPerformanceFrequency(&hz);
    const bool ndi=ini.get("Automation","bench_protocol","udp")=="ndi" && (mode=="throughput" || mode=="modes");
    const bool jpegDetail=!ndi && ini.get("Sender","jpeg_detail","0")=="1";
    // The trial record and every per-rate sender INI must use the same resolved values.
    const bool jpegRestart=ini.get("Sender","jpeg_restart","0")=="1";
    const int dxjpPayload=ini.get("Sender","dxjp_payload","1200")=="1400"?1400:1200;
    const bool gpuBoost=ini.get("Sender","gpu_boost","0")=="1";
    const bool gpuFlush=ini.get("Sender","gpu_flush","0")=="1";
    int jpegQuality=std::clamp(std::stoi(ini.get("Automation","bench_quality","88")),70,100);
    const auto fastWake=mode=="throughput"?ini.get("Automation","bench_fast_wake","inherit"):std::string("inherit");
    const bool captureTrace=mode=="throughput" && ini.get("Automation","bench_capture_trace","0")=="1";
    const bool verifyInput=captureTrace && ini.get("Automation","bench_verify_input","0")=="1";
    const int sampleSeconds=std::clamp(std::stoi(ini.get("Automation","bench_sample","60")),10,180);
    const bool stability=mode=="tune" && ini.get("Automation","bench_stability","0")=="1";
    V measuredCurve=V::object();
    std::map<int,RateCandidate> rateCandidates;
    std::ofstream trajectory;
    if(stability){
        trajectory.open(folder/L"tracking.csv");
        trajectory<<"fps,gain100,curve,fast,ms,world,x,y\n";
    }
    int fps=0;
    const auto startedAt=GetTickCount64();
    std::string lastPhase="setup";
    std::map<int,double> scores;
    std::map<int,int> successes;
    std::vector<std::wstring> rejectedSegments;
    auto record=[&](const std::string& phase,V data=V::object()){
        LARGE_INTEGER q;QueryPerformanceCounter(&q);
        data["qpc"]=q.QuadPart;data["frequency"]=hz.QuadPart;
        data["phase"]=phase;data["fps"]=phase=="tracking_rate_candidate"?data.at("rate").asInt():fps;
        if(phase=="tracking_result" && !data.at("valid").asBool()){
            const wchar_t* hint=trackingHint(data);
            data["hint"]=wideToUtf8(hint);
            rejectedSegments.push_back(std::to_wstring(fps)+L" FPS · 倍率 "+
                std::to_wstring(static_cast<int>(std::round(data.at("gain").asDouble()*100)))+L"%"+
                (data.at("curve").asBool()?L" · 曲线开":L" · 曲线关")+
                (data.at("fast").asBool()?L" · 快速":L" · 慢速")+L" · "+hint);
        }
        lastPhase=phase;events<<data.dump()<<std::endl; if(observe) observe(data);
        return q.QuadPart;
    };
    auto check=[](bool ok,const std::string& error){if(!ok) throw std::runtime_error(error);};
    struct Guard {
        HANDLE handle=CreateMutexW(nullptr,TRUE,L"Local\\EtherStreamKmTrial");
        bool owned=handle && GetLastError()!=ERROR_ALREADY_EXISTS;
        ~Guard(){if(owned)ReleaseMutex(handle);if(handle)CloseHandle(handle);}
    } guard;
    notice(L"日志 "+folder.wstring());
    if(!guard.owned){notice(L"已有联调任务");return 2;}
    McpClient phone;
    PhoneTrial t(phone);
    const bool adaptive=mode=="adaptive";
    const auto pointer=PointerSettings::read();
    auto checkPointer=[&]{
        const auto current=PointerSettings::read();
        if(!pointer.matches(current)){
            record("pointer_changed",current.describe());
            throw std::runtime_error("鼠标速度或加速设置变化，无法比较本轮结果。请保持设置不变后重新调参。");
        }
    };
    V device;
    const bool modes=mode=="modes";
    const bool capacity=mode=="capacity";
    const bool calibration=mode=="calibrate";
    const bool needsMouse=mode!="rateplan" && mode!="assess" && mode!="scheduler" && !modes && !capacity && mode!="throughput";
    POINT old{};GetCursorPos(&old);
    struct RestoreCursor {POINT pos; bool active; ~RestoreCursor(){if(active) SetCursorPos(pos.x,pos.y);}} restore{old,needsMouse};
    std::unique_ptr<RawMouse> raw;
    TrialTrace trace(t,folder,hz.QuadPart);
    bool traceAttempted=false;
    V initialStatus;
    std::map<std::string,V> saved;
    const bool manageModel=mode=="throughput" || mode=="tune";
    const auto requestedModel=manageModel?ini.get("Automation","bench_model_id",""):std::string();
    const bool strictDrops=mode=="throughput" && ini.get("Automation","bench_zero_drops","0")=="1";
    std::string originalId;
    bool switchPending=false;
    int restoreAttempts=0;
    bool restoreVerified=false;
    auto restoreTrial=[&](){
        if(restoreVerified)return true;
        if(!manageModel || initialStatus.isNull())return t.restore();
        // Only retry unfinished cleanup. Never replay a test or override a third selection.
        for(;restoreAttempts<3;){
            if(restoreAttempts++)Sleep(250);
            try {
                if(!t.restore())continue;
                bool verified=true;
                for(auto& entry:saved)if(t.read(entry.first).dump()!=entry.second.dump())verified=false;
                if(!verified)continue;
                auto current=switchPending?t.selectIdle(requestedModel,originalId):t.settledStatus();
                if(current.at("stream").at("receiving").asBool(true) ||
                   current.at("mouse").at("output").asBool(true) ||
                   current.at("inference").at("running").asBool(true) ||
                   current.at("performanceEnabled").dump()!=initialStatus.at("performanceEnabled").dump() ||
                   current.at("model").at("activeId").dump()!=initialStatus.at("model").at("activeId").dump())continue;
                restoreVerified=true;
                return true;
            }catch(const std::exception&){ }
        }
        return false;
    };
    try {
        std::string error;
        auto host=ini.get("Automation","phone_host");
        IN_ADDR ip{};
        check(InetPtonA(AF_INET,host.c_str(),&ip)==1,"Phone IPv4 required");
        bool connected=phone.connect(host,std::stoi(ini.get("Automation","phone_port","8765")),
                                     ini.get("Automation","phone_token"),&error);
        check(connected,error);
        auto status=t.call("app_status");
        if(needsMouse && status.at("followAxis").asInt()!=0)
            throw std::runtime_error("请先在手机「鼠标 → 瞄准设置 → 跟随方向」选择双轴，再运行鼠标联调");
        check(!status.at("stream").at("receiving").asBool() && !status.at("mouse").at("output").asBool(),
              "请先在手机停流并关闭鼠标输出");
        if(ndi)check(!status.at("stream").at("ndiRestartRequired").asBool(),
                     "NDI 网卡配置已改变，请彻底退出并重新打开手机应用");
        if(manageModel){
            check(status.at("foreground").asBool() && !status.at("inference").at("running").asBool(true),
                  "foreground idle phone required");
            initialStatus=status;
            originalId=status.at("model").at("activeId").asString();
            if(!requestedModel.empty()){
                check(!originalId.empty() && status.at("inference").at("state").asString()=="IDLE",
                      "select a model and wait for idle before a temporary trial");
                auto library=t.call("model_list");
                bool found=false;
                for(const auto& model:library.at("models").asArray())
                    if(model.at("id").asString()==requestedModel)found=true;
                check(found,"unknown modelId");
            }
        }
        auto mouse=t.call("mouse_status");
        const bool makcu=mouse.at("kind").asString()=="makcu";
        if(needsMouse) check(mouse.at("connected").asBool() && !mouse.at("output").asBool(true) &&
            mouse.at("buttons").asInt(-1)==0 &&
            (makcu || mouse.at("status").asString().find("KMBoxNet 已验证")!=std::string::npos),
            "请连接 MAKCU 或已验证的 KMBoxNet，松开按键并关闭输出");
        V meta=PhoneTrial::arg("folder",wideToUtf8(folder.wstring()));
        int side=320;
        auto policy=ini.get("Automation","udp_policy","auto");
        check(policy=="auto" || policy=="system" || policy=="fast","invalid UDP policy");
        meta["udpPolicy"]=policy;
        if(!calibration){
        auto id=requestedModel.empty()?status.at("model").at("activeId").asString():requestedModel;
        auto model=t.call("model_inspect",PhoneTrial::arg("id",id));
        const auto& input=model.at("inputs")[0];
        const auto& shape=input.at("shape");
        check(shape.size()==4 && shape[0].asInt()==1 && shape[3].asInt()==3 &&
              shape[1].asInt()==shape[2].asInt() && shape[1].asInt()>=32 && shape[1].asInt()<=4096 &&
              input.at("type").asString()=="INT8","square NHWC INT8 model required");
        side=static_cast<int>(shape[1].asInt());
        meta["crop"]=side;
        meta["model"]=model.at("sha256");
        meta["modelId"]=id;
        if(manageModel){
            meta["originalModelId"]=originalId;
            meta["requireZeroDrops"]=strictDrops;
            if(!requestedModel.empty() && id!=originalId){
                checkTrialStop(cancel);
                switchPending=true;
                status=t.selectIdle(originalId,id);
                checkTrialStop(cancel);
            }
        }
        if (needsMouse && !adaptive) checkBenchCategory(model.at("classCount"), t.read("classRules"));
        }
        meta["captureTrace"]=captureTrace;meta["verifyInput"]=verifyInput;
        if(fastWake!="inherit")meta["fastWake"]=fastWake=="1";
        if(!ndi && !calibration){meta["jpegRestart"]=jpegRestart;meta["dxjpPayload"]=dxjpPayload;}
        meta["jpegDetail"]=jpegDetail;meta["gpuBoost"]=gpuBoost;meta["gpuFlush"]=gpuFlush;meta["jpegQuality"]=ndi?0:jpegQuality;
        meta["protocol"]=ndi?"ndi":"udp";meta["kind"]=mouse.at("kind");meta["version"]=status.at("version");
        meta["mouse"]=mouse.at("status");meta["mode"]=mode; record("start",meta);
        if(mode=="assess" || mode=="scheduler"){
            if(!status.at("foreground").asBool())throw std::runtime_error("open phone app");
            return assess(ini,t,status,side,record,notice,fps,cancel,mode=="scheduler",rates);
        }
        if(adaptive){
            check(pointer.valid,"无法读取系统指针设置，请返回本机桌面后重试");
            record("pointer_start",pointer.describe());
            notice(L"系统指针速度 "+std::to_wstring(pointer.speed)+(pointer.mouse[2]?L"/20 · 加速开":L"/20 · 加速关")+L" · 调参期间请保持不变");
            check(status.at("foreground").asBool() && !status.at("inference").at("running").asBool(true)
                && !t.read("trigger").asBool(true),"请停推理、关闭扳机并保持手机在前台");
            check(mouse.at("trialLeaseMs").asInt()==1000 && mouse.at("buttonStamp").asInt(-1)>=0,
                "请更新手机应用并连接支持按键保护的盒子");
            notice(L"一键调参 1/3 · 设备评估中，稍后会移动鼠标，F1 停止");
            assess(ini,t,status,side,record,notice,fps,cancel,false,rates,nullptr,&device);
            checkPointer();
            checkTrialStop(cancel);
            const auto after=t.call("mouse_status");
            check(after.at("connected").asBool() && !after.at("output").asBool(true) &&
                after.at("kind").asString()==mouse.at("kind").asString() && after.at("buttons").asInt(-1)==0 &&
                after.at("buttonStamp").asInt(-1)==mouse.at("buttonStamp").asInt(-2),
                "评估时检测到鼠标按键或设备变化，已停止");
            rates={static_cast<int>(device.at("stable").asInt())};
            jpegQuality=static_cast<int>(device.at("quality").asInt());
            t.set("incrementalJpeg",device.at("incremental"));
        }
        if(mode=="rateplan" || (mode=="tune" && rates.empty())){
            check(status.at("foreground").asBool() && !status.at("inference").at("running").asBool(true),
                  "idle foreground phone required");
            std::vector<int> picked;
            assess(ini,t,status,side,record,notice,fps,cancel,false,rates,&picked);
            rates=picked;
            if(mode=="rateplan"){
                check(t.restore(),"rate plan restore failed");
                record("completed",PhoneTrial::arg("restored",true));
                return 0;
            }
            auto after=t.call("mouse_status");
            check(after.at("connected").asBool() && !after.at("output").asBool(true) &&
                  after.at("kind").asString()==mouse.at("kind").asString() &&
                  after.at("buttons").asInt(-1)==0 && after.at("buttonStamp").asInt(-1)==mouse.at("buttonStamp").asInt(-2),
                  "mouse changed during rate preflight");
        }
        if(needsMouse) raw=std::make_unique<RawMouse>(folder/L"hid.csv");
        if(needsMouse && makcu && !adaptive) trace.start();
        TargetScene scene;
        scene.setCrop(side);
        bool opened=scene.open(utf8ToWide(ini.get("Automation","target_image")),&error);
        check(opened,error);
        auto size=scene.imageSize();
        check(calibration || (size.cx>=side && size.cy>=side &&
              GetSystemMetrics(SM_CXSCREEN)>=side && GetSystemMetrics(SM_CYSCREEN)>=side),
              "source or display smaller than model");
        if(needsMouse) scene.resetCamera();
        else scene.setPanGain(0);
        auto checkpoint=[&]{
            checkTrialStop(cancel);
            if(!scene.visible())throw TrialCancelled("scene_closed");
        };
        auto wait=[&](DWORD ms){
            if(stability && ms<=5){checkpoint();Sleep(ms);return;}
            ULONGLONG end=GetTickCount64()+ms;
            do {
                checkpoint();
                Sleep(10);
            }while(GetTickCount64()<end);
        };

        auto summarize=[&](std::string phase,size_t start,LONGLONG after=0,size_t end=SIZE_MAX){
            auto s=raw->sum(start,false,after,end);
            V data=PhoneTrial::arg("moves",s.moves);data["dx"]=s.x;data["dy"]=s.y;
            if(phase=="release" || phase=="moving"){
                data["leftExcursion"]=s.drift.left;
                data["rightExcursion"]=s.drift.right;
                data["driftVerified"]=s.drift.valid();
            }
            if(after && s.moves){
                data["firstAfterMs"]=1000.0*(s.firstMove-after)/hz.QuadPart;
                data["lastAfterMs"]=1000.0*(s.lastMove-after)/hz.QuadPart;
            }
            data["down"]=s.down;data["up"]=s.up;data["otherButtons"]=s.otherButtons;record(phase,data);return s;
        };
        wait(300);
        if(needsMouse && !adaptive){
        auto& hid=*raw;
        double cross[2]{},energy[2]{};
        int largest=0;
        std::vector<double> firstMs,lastMs,spreadMs;
        for(int axis:{0,1}) for(int value:{2,-2,4,-4,8,-8,12,-12}) {
            int dx=axis?0:value,dy=axis?value:0;
            auto start=hid.mark();V args=PhoneTrial::arg("dx",dx);args["dy"]=dy;
            const auto sentAt=record("command",args);
            check(t.call("mouse_raw_move",args).at("sent").asBool(),"raw command rejected");
            wait(100);
            auto sample=hid.sum(start,true);
            V response=PhoneTrial::arg("moves",sample.moves);
            response["dx"]=sample.x;response["dy"]=sample.y;
            response["down"]=sample.down;response["up"]=sample.up;
            if(sample.moves){
                auto ms=[&](LONGLONG delta){return 1000.0*delta/hz.QuadPart;};
                firstMs.push_back(ms(sample.firstMove-sentAt));
                lastMs.push_back(ms(sample.lastMove-sentAt));
                spreadMs.push_back(ms(sample.lastMove-sample.firstMove));
                response["commandFirstMs"]=firstMs.back();
                response["commandLastMs"]=lastMs.back();
                response["hidSpreadMs"]=spreadMs.back();
            }
            record("response",response);
            check(!sample.moves || sample.firstMove>=sentAt,"movement before command");
            check(sample.x==dx && sample.y==dy && !sample.down && !sample.up && !sample.otherButtons,"HID delta mismatch or button interference");
            cross[axis]+=value*(axis?sample.y:sample.x);
            energy[axis]+=value*value;
            largest=std::max(largest,std::abs(value));
        }
        notice(L"X/Y 16 次 HID 位移核对通过");
        record("verified",PhoneTrial::arg("device",hid.device()));
        if(calibration){
            auto quiet=hid.mark();wait(500);
            const auto idle=summarize("idle",quiet);
            check(!idle.moves && !idle.down && !idle.up && !idle.otherButtons,"标定后仍有位移或按键，请静置鼠标后重测");
            V fit=V::object();fit["xCountsPerUnit"]=cross[0]/energy[0];
            fit["yCountsPerUnit"]=cross[1]/energy[1];fit["verifiedMax"]=largest;
            auto median=[](std::vector<double> values){
                std::sort(values.begin(),values.end());
                return (values[(values.size()-1)/2]+values[values.size()/2])/2;
            };
            fit["commandFirstMedianMs"]=median(firstMs);
            fit["commandLastMedianMs"]=median(lastMs);
            fit["hidSpreadMedianMs"]=median(spreadMs);
            fit["hidSpreadMaxMs"]=*std::max_element(spreadMs.begin(),spreadMs.end());
            traceAttempted=true;trace.finish(hid);record("calibrated",fit);record("completed");return 0;
        }
        scene.setFeedback([&hid]{return hid.camera();});scene.setPanGain(DriftEvidence::pan);
        }
        checkpoint();
        if(!adaptive){t.set("score",0.4);t.set("iou",0.4);}t.set("rootLowLatency",mode=="throughput" && ini.get("Automation","bench_root","0")=="1");
        const auto floorMode=ini.get("Automation","bench_floor","phone");
        if(mode=="throughput" && floorMode!="phone")t.set("rootFloor",floorMode=="1");

        if(!status.at("performanceEnabled").asBool()){ t.stats=true; t.call("performance_set_enabled",PhoneTrial::arg("enabled",true)); }
        if(needsMouse && !adaptive){
        t.set("trigger",false);t.set("recoil",false);t.set("profiles","[]",true);
        t.set("category",2);t.set("range",1);t.set("sens",0.4);
        t.set("kp",0.55);t.set("ki",0);t.set("kd",std::stod(ini.get("Automation","trial_kd","0")));
        t.set("outputMax",16);t.set("ramp",0);t.set("weightX",1);t.set("weightY",1);t.set("lead",false);
        t.set("key",mode=="release"?1:0,true);t.set("automaticAim",mode!="release",true);
        }
        if(stability){
            check(trajectory.good(),"tracking log unavailable");
            t.set("motionCurve",false);
            auto bend=ini.get("Automation","bench_curve_bend","inherit");
            if(bend!="inherit")t.set("curveBend",std::stod(bend));
            auto softness=ini.get("Automation","bench_curve_softness","inherit");
            if(softness!="inherit")t.set("curveSoftness",std::stod(softness));
            V& curve=measuredCurve;
            for(auto key:{"curveMs","curveSoftness","curveBend"})curve[key]=t.read(key);
            record("curve_settings",curve);
        }
        if(manageModel)saved=t.original;
        if(modes) {
            check(status.at("previewEnabled").isBool() && status.at("foreground").asBool() &&
                  !status.at("blackout").asBool() && status.at("page").asString()=="stream",
                  "请在手机打开推理页，退出黑夜，使用 1.21.1 或更新版本");
            t.display=PhoneTrial::arg("preview",status.at("previewEnabled"));t.display["blackout"]=false;
        }
        int port=static_cast<int>(t.read("port").asInt());
        V settings=V::object();
        for(const char* key:{"kp","ki","kd","sens","key","category","iou","score","rootLowLatency","incrementalJpeg","automaticAim"})
            settings[key]=t.read(key);
        record("settings",settings);
        bool passed=true;
        if(rates.empty() && capacity) rates={60,90,120,144,165,200,240};
        if(rates.empty() && mode=="throughput")rates={240};
        if(rates.empty()){
            const int ceilingHz=std::min(240,assessmentRefresh(ini));
            rates={ceilingHz*85/100,ceilingHz};
        }
        for(int rate:rates) {
            if(mode=="release")raw->waitForLeftPress();
            const auto rateBegin=needsMouse?raw->mark():0;
            check(rate>=1 && rate<=240,"test FPS outside 1-240");
            checkpoint();
            fps=rate;
            notice(std::to_wstring(rate)+L" FPS 联调中，按 F1 中止");
            scene.setMotion("static",0,1);if(needsMouse) scene.resetCamera();
            const auto path=folder/(std::to_wstring(rate)+L".ini");
            long long traceBegin=0,traceEnd=0;
            V verdict=V::object();
            const auto writeConfig=[&](){
                std::ofstream cfg(path);
                cfg<<"[Sender]\njpeg_restart="<<int(jpegRestart)<<"\njpeg_detail="<<int(jpegDetail)<<"\ngpu_boost="<<int(gpuBoost)<<"\ngpu_flush="<<int(gpuFlush)<<"\nndi="<<(ndi?1:0)<<"\ndxjp_payload="<<dxjpPayload<<"\nprotocol=udp\nudp_dxjp=1\nudp_raw=0\ncrop="<<side<<"\nquality="<<jpegQuality<<"\nfps="
                   <<fps<<"\ntarget_ip="<<host<<"\nport="<<port<<"\n";
                // Match this run only. A finder can still list a previous sender on a stale port.
                const int trialId=static_cast<int>(GetTickCount64()%2000000000ULL)+1;
                if(fastWake=="0" || fastWake=="1")cfg<<"fast_wake="<<fastWake<<"\n";
                if(verifyInput)cfg<<"verify_input=1\n";
                if(captureTrace)cfg<<"capture_trace=1\n";
                if(ndi)cfg<<"ndi_trial_id="<<trialId<<"\n";
                cfg.close();check(bool(cfg),"INI write failed");
                return trialId;
            };
            int trialId=writeConfig();
            EngineProcess sender;AppError issue;
            if(!ndi){t.stream=true;t.call("stream_start",PhoneTrial::arg("udpPolicy",policy));}
            check(sender.start(L"sender",path.wstring(),issue),"sender failed");
            LARGE_INTEGER senderStarted;
            QueryPerformanceCounter(&senderStarted);
            auto elapsedStartupMs=[&](){
                LARGE_INTEGER now;
                QueryPerformanceCounter(&now);
                return 1000.0*(now.QuadPart-senderStarted.QuadPart)/hz.QuadPart;
            };
            V startup=V::object();
            startup["protocol"]=ndi?"ndi":"udp";
            startup["senderRetries"]=0;
            record("sender",PhoneTrial::arg("log",wideToUtf8(sender.logPath())));
            auto waitForVideo=[&](int timeoutMs){
                const auto deadline=GetTickCount64()+timeoutMs;
                int delay=30;
                do {
                    wait(delay);
                    delay=std::min(150,delay+20);
                    auto fresh=t.call("stream_snapshot");
                    if(!fresh.at("receiving").asBool())return false;
                    const auto age=fresh.at("lastFrameAgeMs").asInt(999);
                    if(fresh.at("width").asInt()>0 && age>=0 && age<250){
                        check(fresh.at("width").asInt()==side && fresh.at("height").asInt()==side,
                              "source dimensions differ from model");
                        startup["observedFrameMs"]=elapsedStartupMs();
                        for(auto field:{"ndiOpenMs","ndiFirstVideoMs","ndiReusedSource","ndiReopened"})
                            if(fresh.contains(field))startup[field]=fresh.at(field);
                        record("first_frame",fresh);
                        return true;
                    }
                }while(GetTickCount64()<deadline);
                return false;
            };
            if(ndi){
                bool ready=false;
                for(int attempt=0;attempt<3 && !ready;++attempt) {
                    if(attempt){
                        if(t.stream){t.call("stream_stop");t.stream=false;}
                        check(sender.stop(issue),"NDI sender stop failed");
                        wait(attempt==1 ? 600 : 2200);
                        // A previous service advertisement may outlive the process.
                        startup["senderRetries"]=attempt;
                        trialId=writeConfig();
                        check(sender.start(L"sender",path.wstring(),issue),"NDI sender restart failed");
                        record("sender_retry",PhoneTrial::arg("log",wideToUtf8(sender.logPath())));
                    }
                    const auto trialName="LanStream-test-"+std::to_string(trialId);
                    const auto suffix="("+trialName+")";
                    std::string source;
                    for(int scan=0;scan<3 && source.empty();++scan){
                        checkpoint();
                        auto found=t.call("ndi_sources",PhoneTrial::arg("trial",trialName));
                        if(found.contains("ndiNetwork")){
                            V network=PhoneTrial::arg("ndiNetwork",found.at("ndiNetwork"));
                            network["ndiAdapterIPv4"]=found.at("ndiAdapterIPv4");
                            network["ndiPreferEthernet"]=found.at("ndiPreferEthernet");
                            network["trial"]=trialName;
                            record("ndi_network",network);
                            check(!found.at("ndiRestartRequired").asBool(),"NDI network changed during discovery");
                        }
                        for(const auto& item:found.at("sources").asArray()){
                            auto s=item.asString();
                            if(s==trialName || (s.size()>=suffix.size() && s.compare(s.size()-suffix.size(),suffix.size(),suffix)==0)){
                                check(source.empty(),"multiple LanStream sources");
                                source=s;
                            }
                        }
                    }
                    if(source.empty()){record("ndi_not_found",PhoneTrial::arg("trial",trialName));continue;}
                    startup["sourceFoundMs"]=elapsedStartupMs();
                    V args=PhoneTrial::arg("protocol","ndi");args["source"]=source;
                    checkpoint();
                    t.stream=true;
                    record(attempt ? "ndi_retry" : "ndi",t.call("stream_start",args));
                    ready=waitForVideo(12000);
                    if(!ready)record("ndi_no_video",PhoneTrial::arg("trial",trialName));
                }
                check(ready,"NDI trial did not deliver a fresh frame");
            } else if(mode=="throughput"){
                check(waitForVideo(4000),"no fresh UDP frame");
            } else wait(600);
            const long long prior=mode=="throughput" ? t.call("performance_latest").at("at").asInt() : 0;
            startup["inferenceRequestMs"]=elapsedStartupMs();
            record("inference",t.call("inference_start"));
            V snapshot;
            // A fresh, empty inference is a valid throughput sample. Keep action tests strict.
            const auto validResult=[&](const V& sample){
                const auto age=sample.at("frameDetectionAgeMs").asInt(999);
                return age>=0 && age<200 && (mode=="throughput"
                    ? (sample.at("receiving").asBool() && sample.at("inference").asString()=="READY")
                    : sample.at("frameDetectionCount").asInt()>0);
            };
            for(int i=0;i<60;i++){
                wait(mode=="throughput" && i<4 ? 35 : 150);snapshot=t.call("stream_snapshot");
                if(validResult(snapshot)) break;
            }
            if(validResult(snapshot) && (mode=="throughput" || ndi)){
                startup["observedResultMs"]=elapsedStartupMs();
                record("startup",startup);
            }
            record("snapshot",snapshot);
            if(mode=="throughput" && ini.get("Automation","bench_root","0")=="1") {
                for(int i=0;i<32 && snapshot.at("rootScheduling").asString()=="STARTING";++i){
                    wait(250);snapshot=t.call("stream_snapshot");
                }
                record("root_observed",snapshot);
                check(snapshot.at("rootScheduling").asString()=="ACTIVE","ROOT requested but not active");
                if(floorMode=="1")check(snapshot.at("rootFloorKHz").asInt()>0,"requested CPU floor not active");
            }
            check(snapshot.at("width").asInt()==side && snapshot.at("height").asInt()==side &&
                validResult(snapshot),
                "no fresh model-size detection");
            if(adaptive){
                notice(L"一键调参 2/3 · 检查桌面供图和手机实际完成速度");
                scene.setMotion("mixed",44,0.15625);
                auto liveRate=[&](){
                    wait(1800);
                    auto stamp=t.call("performance_latest").at("at").asInt();
                    double elapsed=0;long long count=0;
                    for(int i=0;i<12 && elapsed<3.;++i){
                        wait(500);
                        auto sample=t.call("performance_latest");
                        if(sample.at("at").asInt()<=stamp)continue;
                        stamp=sample.at("at").asInt();
                        count+=sample.at("frames").asInt();elapsed+=sample.at("seconds").asDouble();
                    }
                    check(elapsed>=2. && count>0,"桌面供图不足，请检查测试图和收图状态");
                    double actual=count/elapsed;
                    record("desktop_probe",PhoneTrial::arg("actualFps",actual));
                    return actual;
                };
                double actual=liveRate();
                if(actual<fps*.95){
                    check(sender.stop(issue),"sender stop failed");
                    fps=static_cast<int>(actual*.97);
                    check(fps>=15,"电脑供图低于 15 帧，已停止");
                    writeConfig();
                    check(sender.start(L"sender",path.wstring(),issue),"sender restart failed");
                    check(liveRate()>=fps*.95,"降档后供图仍不稳定，请关闭其他负载后重试");
                }
                auto healthy=[&](){
                    checkPointer();
                    auto current=t.call("app_status");
                    const auto keys=t.call("mouse_status");
                    auto eventsSeen=raw->sum(rateBegin);
                    check(!eventsSeen.down && !eventsSeen.up && !eventsSeen.otherButtons &&
                        keys.at("connected").asBool() && !keys.at("output").asBool(true) &&
                        keys.at("buttons").asInt(-1)==0 && keys.at("kind").asString()==mouse.at("kind").asString() &&
                        keys.at("buttonStamp").asInt(-1)==mouse.at("buttonStamp").asInt(-2) &&
                        current.at("foreground").asBool() &&
                        current.at("model").at("activeId").asString()==meta.at("modelId").asString() &&
                        assessmentRefresh(ini)==device.at("refresh").asInt(),
                        "手机、鼠标或屏幕状态改变，已取消推荐");
                    checkpoint();
                };
                healthy();
                // A source bitmap is rarely centered on the controller's actual
                // aim point. Measure the settled static offset under the same
                // guarded mouse lease, without shifting the motion ground truth.
                {
                    notice(L"静止校准中 · 正在对齐测试图目标，请勿操作鼠标");
                    PhoneTrial align(phone);
                    align.verifySettings=true;
                    align.temporaryTune=true;
                    align.set("profiles","[]");align.set("key",0);align.set("category",-1);
                    align.set("automaticAim",true);align.set("lead",false);align.set("recoil",false);
                    align.set("sens",.9);align.set("range",1.);align.set("outputMax",8.);
                    align.set("kp",.8);align.set("ki",0.);align.set("kd",0.);
                    // A clipped torso moves its box center as the crop moves.
                    // Prefer a stable, enclosed head for *image alignment only*.
                    // Never change the active model's category policy.
                    POINT shift{};
                    scene.setMotion("static",0,1);
                    scene.resetCamera();
                    wait(360);
                    std::vector<LONG> xs,ys;
                    long long previous=-1;
                    for(int sampleIndex=0;sampleIndex<5;++sampleIndex){
                        wait(50);
                        auto view=t.call("stream_snapshot");
                        const auto sequence=view.at("frameSequence").asInt(-1);
                        if(sequence<0 || sequence==previous || view.at("frameDetectionAgeMs").asInt(999)>120)continue;
                        previous=sequence;
                        const auto& detections=view.at("detections").asArray();
                        int matches=0;
                        POINT candidate{};
                        for(const auto& head:detections){
                            if(head.at("category").asInt(-1)!=2)continue;
                            double x=(head.at("left").asDouble()+head.at("right").asDouble())*.5;
                            double y=(head.at("top").asDouble()+head.at("bottom").asDouble())*.5;
                            if(x<side*.1 || y<side*.1 || x>side*.9 || y>side*.9)continue;
                            for(const auto& body:detections){
                                if(body.at("category").asInt(-1)!=0 || x<body.at("left").asDouble() ||
                                   x>body.at("right").asDouble())continue;
                                double top=body.at("top").asDouble(),bottom=body.at("bottom").asDouble();
                                if(y<top || y>top+.45*(bottom-top))continue;
                                ++matches;
                                candidate={std::lround(side*.5-x),std::lround(side*.5-y)};
                                break;
                            }
                        }
                        if(matches==1){xs.push_back(candidate.x);ys.push_back(candidate.y);}
                    }
                    auto stable=[](std::vector<LONG>& values){
                        std::sort(values.begin(),values.end());
                        return values.size()>=3 && values.back()-values.front()<=5;
                    };
                    if(stable(xs) && stable(ys)){
                        shift={xs[xs.size()/2],ys[ys.size()/2]};
                        scene.alignBitmap(shift);
                    }
                    V seed=PhoneTrial::arg("offsetX",static_cast<int>(shift.x));
                    seed["offsetY"]=static_cast<int>(shift.y);seed["samples"]=static_cast<int>(xs.size());
                    record("image_anchor",seed);
                    bool centered=false;
                    for(int pass=0;pass<4 && !centered;++pass){
                        scene.setMotion("static",0,1);
                        scene.resetCamera();
                        wait(320);
                        healthy();
                        auto anchor=scene.worldCenter();
                        auto snap=t.call("stream_snapshot");
                        check(snap.at("frameDetectionCount").asInt()>0 && snap.at("frameDetectionAgeMs").asInt(999)<150,
                            "静止校准未找到目标，请换一张单目标图片");
                        auto lease=align.startGuarded(mouse.at("buttonStamp").asInt());
                        wait(380);
                        auto current=t.call("stream_snapshot",PhoneTrial::arg("trialId",lease));
                        check(current.at("trialRenewed").asBool() && current.at("frameDetectionCount").asInt()>0,
                            "静止校准时目标丢失或输出中止");
                        POINT before{},after{};
                        check(GetCursorPos(&before)!=FALSE,"cursor not available");
                        wait(150);
                        align.enable(false);wait(60);
                        check(GetCursorPos(&after)!=FALSE,"cursor not available");
                        healthy();
                        LONG dx=after.x-anchor.x,dy=after.y-anchor.y;
                        V sample=PhoneTrial::arg("passIndex",pass+1);
                        sample["dx"]=static_cast<int>(dx);sample["dy"]=static_cast<int>(dy);
                        sample["offsetX"]=static_cast<int>(shift.x);sample["offsetY"]=static_cast<int>(shift.y);
                        record("alignment",sample);
                        check(std::abs(before.x-after.x)<=6 && std::abs(before.y-after.y)<=6,
                            "静止目标未稳定，请用清晰单目标测试图");
                        centered=std::abs(dx)<=3 && std::abs(dy)<=3;
                        if(!centered){
                            shift.x-=dx;shift.y-=dy;
                            check(std::abs(shift.x)<=side/2 && std::abs(shift.y)<=side/2,"目标偏移过大，请换图");
                            scene.alignBitmap(shift);
                        }
                    }
                    check(align.restore(),"静止校准后恢复失败");
                    check(centered,"无法对齐目标，请选单目标图片重新测试");
                }
                healthy();
                notice(L"一键调参 3/3 · 八场景正序、反序和镜像验证，F1 停止");
                Tuner paired;
                if(!paired.start(phone,scene,"mixed",6400,notice,&error,true,fps))throw std::runtime_error(error);
                int last=-1;
                while(paired.running()){
                    wait(100);
                    checkPointer();
                    auto keys=raw->sum(rateBegin);
                    check(!keys.down && !keys.up && !keys.otherButtons,"检测到按键，已停止试调");
                    auto info=paired.status();
                    int done=static_cast<int>(info.at("progress").asInt());
                    if(last!=done){
                        last=done;
                        auto p=PhoneTrial::arg("progress",done);
                        p["total"]=info.at("total");p["order"]=info.at("phase");
                        record("paired_progress",p);
                        notice(L"八场景 "+std::to_wstring(done)+L" / "+std::to_wstring(info.at("total").asInt()));
                    }
                }
                paired.stop();
                auto result=paired.status();
                record("paired_result",result);
                check(result.at("bestOk").asBool(),"未找到双轴都有效的参数，请检查目标位置和鼠标反馈。"+result.at("error").asString());
                check(result.at("recommendationReady").asBool() && result.at("mirrorOk").asBool() &&
                    result.at("bestOk").asBool() && result.at("bestRepeatScore").isNumber(),
                    "双向试调未通过 "+result.at("error").asString());
                healthy();
                t.call("stream_stop");t.stream=false;
                check(sender.stop(issue),"sender stop failed");
                check(restoreTrial(),"restore failed");
                healthy();
                check(!t.call("app_status").at("stream").at("receiving").asBool(true),"phone stop failed");
                auto report=PhoneTrial::arg("modelId",meta.at("modelId"));
                report["kind"]=mouse.at("kind");report["source"]="grid";
                report["params"]=result.at("best");report["score"]=result.at("bestRepeatScore");
                auto recommendation=PhoneTrial::arg("report",report);
                recommendation["pointer"]=pointer.describe();
                recommendation["device"]=device;recommendation["applied"]=false;
                checkpoint();
                t.call("device_assessment",device);
                checkpoint();
                checkPointer();
                bool stored=t.storeRecommendation(report);
                recommendation["storedOnPhone"]=stored;
                record("recommendation",recommendation);
                check(stored,"手机未确认调参结果，请查看电脑报告");
                record("completed");
                notice(L"调参完成 · "+std::to_wstring(fps)+L" FPS · 指针 "+std::to_wstring(pointer.speed)+(pointer.mouse[2]?L"/20 加速开":L"/20 加速关")+L" · 建议未应用");
                return 0;
            }
            bool hasTarget=false;
            for(const auto& box:snapshot.at("detections").asArray())
                if(box.at("category").asInt(-1)==2) hasTarget=true;
            if(!hasTarget && needsMouse){
                for(int retry=0;retry<10 && !hasTarget;++retry){
                    wait(80);
                    auto view=t.call("stream_snapshot");
                    for(const auto& box:view.at("detections").asArray()) if(box.at("category").asInt(-1)==2) hasTarget=true;
                }
                check(hasTarget,"测试图中心未识别到类别 2。请换图，确认模型尺寸和置信度设置。");
            }
            if(modes){
                // Rotate the three positions equally. Skip warmup and stale snapshots.
                for(const char state:std::string("ABCBCACAB")){
                    V args=PhoneTrial::arg("preview",state!='B');args["blackout"]=state=='C';
                    auto active=t.call("display_set",args);
                    check(active.at("blackout").asBool()==(state=='C') &&
                        active.at("previewVisible").asBool()==(state=='A'),"display mode mismatch");
                    std::string label(1,state);
                    record("mode",PhoneTrial::arg("display",label));
                    notice(std::to_wstring(rate)+L" FPS "+(state=='A'?L"默认预览":state=='B'?L"关闭预览":L"黑夜"));
                    wait(2200);
                    auto since=t.call("performance_latest").at("at").asInt();
                    int samples=0;
                    double speed=0;
                    for(int i=0;i<16;++i){
                        wait(500);
                        auto perf=t.call("performance_latest");
                        auto at=perf.at("at").asInt();
                        if(at<=since) continue;
                        since=at;
                        check(perf.at("preview").asBool()==(state=='A') && perf.at("size").asString()==std::to_string(side)+"x"+std::to_string(side),
                             "preview or resolution changed");
                        perf["display"]=label;record("performance",perf);
                        ++samples;speed+=perf.at("inferenceFps").asDouble();
                    }
                    auto end=t.call("app_status");
                    check(end.at("foreground").asBool() && end.at("blackout").asBool()==(state=='C') &&
                        end.at("previewVisible").asBool()==(state=='A') && end.at("inference").at("running").asBool()
                        && !end.at("mouse").at("output").asBool() && samples>=5,"display test interrupted");
                    notice(L"推理均值 "+std::to_wstring(speed/samples).substr(0,6)+L" FPS");
                    record("mode_end",PhoneTrial::arg("display",label));
                }
            } else if(capacity){
                wait(2200);
                auto stamp=t.call("performance_latest").at("at").asInt();
                long long peak=0,done=0,lost=0;
                double seconds=0;
                for(int i=0;i<22;i++){
                    wait(510);
                    auto v=t.call("performance_latest");
                    if(v.at("at").asInt()<=stamp)continue;
                    stamp=v.at("at").asInt();
                    check(v.contains("peakSecondFrames"),"update phone to 1.21.3");
                    peak=std::max(peak,v.at("peakSecondFrames").asInt());
                    done+=v.at("frames").asInt();
                    seconds+=v.at("seconds").asDouble();
                    lost+=v.at("encodedOverwrites").asInt()+v.at("decodedOverwrites").asInt()
                         +v.at("rejectedJpeg").asInt()+v.at("missingSequences").asInt();
                    record("performance",v);
                }
                check(peak>0 && seconds>0,"no full second");
                V stats=PhoneTrial::arg("peakSecondFrames",peak);
                stats["done"]=done;stats["loss"]=lost;stats["sampleSeconds"]=seconds;
                record("capacity",stats);
            } else if(mode=="throughput") {
                SampleWindows stats(side,ndi,prior);
                auto meter=[&](){
                    try{return t.call("stream_clock");}catch(...){return V();}
                };
                const auto first=meter();
                scene.resetPaintStats();
                traceBegin=captureClockUs();
                const auto begin=GetTickCount64();
                long long maxPoll=0;
                for(int i=0;i<sampleSeconds;i++){
                    auto due=begin+1000ULL*(i+1);
                    auto now=GetTickCount64();
                    if(now<due)wait(static_cast<DWORD>(due-now));
                    checkpoint();
                    const auto poll=GetTickCount64();
                    stats.ingest(t.call("performance_history",PhoneTrial::arg("limit",6)),record);
                    maxPoll=std::max(maxPoll,static_cast<long long>(GetTickCount64()-poll));
                }
                const auto elapsed=GetTickCount64()-begin;
                traceEnd=captureClockUs();
                const auto last=meter();
                const int count=stats.count;
                const double low=stats.low,total=stats.total;
                const int target=std::max(1,sampleSeconds-std::max(2,sampleSeconds/12));
                const int requiredWindows=std::max(1,target*rate/180);
                V summary=PhoneTrial::arg("windows",count);
                summary["requiredWindows"]=requiredWindows;
                summary["scenePaints"]=scene.paintCount();
                summary["sceneMaxPaintGapUs"]=scene.paintGapUs();
                summary["elapsedMs"]=static_cast<long long>(elapsed);
                summary["maxHistoryRpcMs"]=maxPoll;
                summary["sustainedFps"]=count?V(stats.sustained()):V();
                const double dt=(last.at("ns").asDouble()-first.at("ns").asDouble())/1e9;
                auto delta=[&](const char* key,double scale){
                    double a=first.at(key).asDouble(-1),b=last.at(key).asDouble(-1);
                    return dt>0 && first.at("ns").asDouble()>0 && a>=0 && b>=a ? V((b-a)*scale/dt):V();
                };
                summary["cpuPercent"]=delta("cpuMs",0.1);
                summary["rxMbps"]=delta("rxBytes",8e-6);
                summary["meterUnavailable"]=summary.at("cpuPercent").isNull() || summary.at("rxMbps").isNull();
                summary["minInclusive"]=rate*.95;
                summary["mean"]=count?V(total/count):V();
                summary["min"]=count?V(low):V();
                summary["invalidWindows"]=stats.invalid;
                summary["historyGaps"]=stats.gaps;
                summary["complete"]=stats.complete(requiredWindows);
                summary["observedDrops"]=stats.drops;
                summary["worstPhoneP95"]=count?V(stats.worst):V();
                summary["ratePassed"]=stats.passes(requiredWindows,rate);
                summary["zeroDrops"]=stats.drops==0;
                verdict["historyComplete"]=stats.complete(requiredWindows);
                verdict["ratePassed"]=summary.at("ratePassed");
                verdict["observedDrops"]=stats.drops;
                verdict["zeroDrops"]=stats.drops==0;
                verdict["requireZeroDrops"]=strictDrops;
                record("throughput",summary);
                check(count>0,"no valid performance windows");
                notice(L"推理 FPS 平均 "+std::to_wstring(total/count).substr(0,6)+L" 最低 "+std::to_wstring(low).substr(0,6));
                if(!stats.passes(requiredWindows,rate)) passed=false;
            } else {
                check(t.call("app_status").at("inference").at("running").asBool(),"inference not running");
                auto& hid=*raw;
                trace.sample(false);
                t.enable(true);
                if(stability){
                    rateCandidates[fps]=stabilityTrial(t,scene,hid,trace,fps,ini.get("Automation","bench_gains","40 60 80 100"),trajectory,record,wait,check,scores,successes);
                } else if(mode=="tune"){
                    // The camera responds to raw counts. Score displacement relative
                    // to the settled target, independent of the source image origin.
                    for(int gain:{20,40,60}){
                        scene.setMotion("static",0,1);
                        t.set("sens",gain/100.0);
                        scene.resetCamera();
                        wait(2000);
                        size_t quiet=hid.mark();wait(800);
                        auto stopped=summarize("settled",quiet);
                        auto ref=scene.screenCenter();
                        auto found=t.call("stream_snapshot");record("candidate_fixed",found);
                        const auto fresh=[](const V& v){
                            auto age=v.at("frameDetectionAgeMs").asInt(-1);
                            if(age<0 || age>150 || !v.at("receiving").asBool() ||
                               v.at("inference").asString()!="READY")return false;
                            for(const auto& box:v.at("detections").asArray())
                                if(box.at("category").asInt(-1)==2) return true;
                            return false;
                        };
                        bool valid=!stopped.moves && fresh(found);
                        int probes=1,stale=fresh(found)?0:1;
                        record("candidate",PhoneTrial::arg("gain",gain/100.0));
                        scene.setMotion("drift",DriftEvidence::amplitude,0.75);
                        auto mark=hid.mark();
                        auto begin=GetTickCount64();
                        std::vector<double> samples;
                        auto nextProbe=begin+500;
                        while(GetTickCount64()-begin<4000){
                            wait(10);
                            auto pos=scene.screenCenter();
                            samples.push_back(std::hypot(double(pos.x-ref.x),double(pos.y-ref.y)));
                            if(GetTickCount64()>=nextProbe){
                                auto probe=t.call("stream_snapshot");
                                ++probes;
                                if(!fresh(probe))++stale;
                                nextProbe=GetTickCount64()+500;
                            }
                        }
                        auto motion=summarize("candidate_motion",mark);
                        auto last=t.call("stream_snapshot");record("candidate_end",last);
                        ++probes;
                        if(!fresh(last))++stale;
                        check(!samples.empty(),"no motion samples");
                        valid=valid && motion.moves>0 && !stale && probes>=8 && samples.size()>=200;
                        check(!motion.down && !motion.up && !stopped.down && !stopped.up,"button interference during tune");
                        std::sort(samples.begin(),samples.end());
                        double mean=0;for(double v:samples)mean+=v;
                        mean/=samples.size();
                        double p95=samples[static_cast<size_t>(std::ceil(0.95*samples.size()))-1];
                        V row=PhoneTrial::arg("gain",gain/100.0);
                        row["mean"]=mean;row["p95"]=p95;row["valid"]=valid;
                        row["samples"]=static_cast<int>(samples.size());
                        row["probes"]=probes;row["invalidProbes"]=stale;
                        row["moves"]=motion.moves;row["settledMoves"]=stopped.moves;
                        row["score"]=mean+0.3*p95;
                        record("score",row);
                        if(valid){scores[gain]+=mean+0.3*p95;++successes[gain];}
                    }
                } else if(mode=="release"){
                    scene.setMotion("drift",DriftEvidence::amplitude,0.75);
                    auto before=t.call("mouse_status");
                    check(before.at("buttons").asInt(-1)==0,"release button before test");
                    long long seq=0;
                    for(const auto& e:before.at("buttonEvents").asArray()) seq=e.at("seq").asInt();
                    size_t press=hid.mark();
                    record("waiting_for_left"); notice(L"请按住盒子鼠标 左键约 2 秒后松开");
                    auto deadline=GetTickCount64()+120000;
                    size_t heldStart=SIZE_MAX;
                    while(GetTickCount64()<deadline && (heldStart=hid.heldFrom(press,hz.QuadPart*14/10))==SIZE_MAX) wait(10);
                    check(heldStart!=SIZE_MAX,"no physical hold >= 1.4 s");
                    auto start=hid.afterRelease(heldStart);
                    auto held=summarize("release",heldStart,0,start);
                    check(held.down==1 && held.up==1 && !held.otherButtons && held.moves>0,"missing physical hold/release");
                    wait(1000);
                    const auto tailUp=summarize("after_release",start);
                    check(!tailUp.down && !tailUp.up && !tailUp.otherButtons,"additional click after release");
                    int afterUp=tailUp.moves;
                    notice(L"松键后位移事件 "+std::to_wstring(afterUp));
                    if(afterUp) passed=false;
                    if(!held.drift.valid()){record("horizontal_motion_unverified");passed=false;notice(L"未验证左右跟随。请检查类别 2 是否始终可见，再静置鼠标重测。");}
                    trace.sample(true);
                    auto after=t.call("mouse_status");
                    check(after.at("connected").asBool() && after.at("buttons").asInt(-1)==0,"phone not released");
                    if(makcu){
                        V edges=V::array();
                        for(const auto& e:after.at("buttonEvents").asArray())
                            if(e.at("seq").asInt()>seq) edges.push_back(e.at("mask"));
                        record("phone_edges",PhoneTrial::arg("edges",edges));
                        long long downAt=0,heldNs=0;
                        int holds=0;
                        for(const auto& e:after.at("buttonEvents").asArray()){
                            if(e.at("seq").asInt()<=seq)continue;
                            const auto ns=e.at("elapsedNs").asInt();
                            auto mask=e.at("mask").asInt();
                            if(mask==1)downAt=ns;
                            else if(mask==0 && downAt && ns-downAt>=1350000000LL){
                                heldNs=ns-downAt;++holds;downAt=0;
                            }else downAt=0;
                        }
                        record("phone_hold",PhoneTrial::arg("ms",heldNs/1e6));
                        check(holds==1,"phone long hold mismatch");
                    }
                } else {
                    wait(1900);
                    auto start=hid.mark();record("fixed_begin");wait(2200);
                    auto fixedMoves=summarize("fixed",start).moves;
                    notice(L"固定靶位移事件 "+std::to_wstring(fixedMoves));
                    if(fixedMoves) passed=false;
                    auto fixed=t.call("stream_snapshot");record("fixed_snapshot",fixed);
                    bool confirmed=false;
                    if(fixed.at("frameDetectionAgeMs").asInt(999)<=150)
                        for(const auto& box:fixed.at("detections").asArray())
                            if(box.at("category").asInt(-1)==2)confirmed=true;
                    if(!confirmed){record("fixed_target_missing");passed=false;}
                    record("performance",t.call("performance_latest"));
                    scene.setMotion("drift",DriftEvidence::amplitude,0.75);
                    start=hid.mark();record("moving_begin");wait(4500);
                    auto moving=summarize("moving",start);
                    notice(L"移动靶位移事件 "+std::to_wstring(moving.moves));
                    if(!moving.drift.valid()){record("horizontal_motion_unverified");passed=false;notice(L"未验证左右跟随。请检查类别 2 是否始终可见，再静置鼠标重测。");}
                }
                record("performance",t.call("performance_latest"));
            }
            check(sender.running(),"sender stopped unexpectedly");
            const size_t beforeStop=needsMouse?raw->mark():0;
            record("stop_request");t.call("stream_stop");t.stream=false;
            const auto stopReply=record("stopped");
            if(needsMouse){
            wait(1000);
            auto tail=summarize("after_stop",beforeStop,stopReply);
            if(tail.moves) passed=false;
            auto keys=raw->sum(rateBegin);
            const int expected=mode=="release"?1:0;
            if(keys.down!=expected || keys.up!=expected || keys.otherButtons){
                V detail=PhoneTrial::arg("down",keys.down);
                detail["up"]=keys.up;detail["otherButtons"]=keys.otherButtons;
                record("button_interference",detail);
                throw std::runtime_error("本档出现额外按键或滚轮输入，结果无效。请静置鼠标，仅按提示操作");
            }
            notice(std::to_wstring(rate)+L" FPS 停流后位移事件 "+std::to_wstring(tail.moves));
            }
            if(t.output) t.enable(false);
            if(stability && rate!=rates.back())trace.drain(true);
            auto stopped=t.call("app_status");
            check(!stopped.at("stream").at("receiving").asBool(true) && !stopped.at("mouse").at("output").asBool(true),"phone stop failed");
            check(sender.stop(issue),"sender stop failed");
            if(captureTrace){
                auto report=captureReport(path.wstring()+L".capture.csv",traceBegin,traceEnd,verifyInput);
                record("capture_trace",report);
                verdict["traceValid"]=report.at("valid");
                if(verifyInput)verdict["inputStable"]=report.at("inputStable");
                if(!report.at("valid").asBool() || (verifyInput && !report.at("inputStable").asBool()))passed=false;
            }
            if(mode=="throughput"){
                V reasons=V::array();
                if(!verdict.at("historyComplete").asBool())reasons.push_back("incomplete_history");
                else if(!verdict.at("ratePassed").asBool())reasons.push_back("low_fps");
                if(!verdict.at("zeroDrops").asBool())reasons.push_back("observed_drops");
                if(captureTrace && !verdict.at("traceValid").asBool())reasons.push_back("invalid_trace");
                if(verifyInput && !verdict.at("inputStable").asBool())reasons.push_back("input_changed");
                verdict["issues"]=reasons;
                verdict["passed"]=verdict.at("ratePassed").asBool() &&
                    (!captureTrace || verdict.at("traceValid").asBool()) &&
                    (!verifyInput || verdict.at("inputStable").asBool()) &&
                    (!strictDrops || verdict.at("zeroDrops").asBool());
                if(!verdict.at("passed").asBool())passed=false;
                record("trial_verdict",verdict);
            }
            wait(350);
        }
        if(raw){traceAttempted=true;trace.finish(*raw);}
        check(restoreTrial(),"restore failed");
        if(manageModel){
            auto restored=PhoneTrial::arg("restored",true);
            restored["modelId"]=originalId;restored["attempts"]=restoreAttempts;
            record("restore",restored);
        }
        if(mode=="tune"){
            // Publish diagnostics after the last trial to keep UI logging outside sampling.
            for(const auto& line:rejectedSegments)notice(line);
            int best=0;
            for(const auto& entry:scores) if(successes[entry.first]==static_cast<int>(rates.size()) && (!best || entry.second<scores[best])) best=entry.first;
            if(stability && passed){
                for(int rate:rates){
                    const auto& pick=rateCandidates.at(rate);
                    V row=PhoneTrial::arg("rate",rate);
                    row["fps"]=rate;
                    row["qualified"]=pick.gain!=0;
                    row["applied"]=false;
                    row["kind"]=mouse.at("kind");
                    row["curveSettings"]=measuredCurve;
                    if(pick.gain){row["sens"]=pick.gain/100.;row["score"]=pick.cost;}
                    else row["reason"]="no_valid_candidate";
                    record("tracking_rate_candidate",row);
                }
            }
            if(!best || !passed){
                record("recommendation_withheld",PhoneTrial::arg("reason",!passed?"stop_check_failed":"incomplete_candidates"));
                record("failed_checks");
                notice(passed?L"没有倍率通过全部帧率测试。请查看失败分段，手机保留上次结果":L"停流检查未通过，本轮不推荐");
                return 1;
            }
            auto recommendation=PhoneTrial::arg("sens",best/100.0);
            recommendation["rates"]=successes[best];
            recommendation["meanScore"]=scores[best]/successes[best];
            recommendation["applied"]=false;
            recommendation["stability"]=stability;
            if(stability){
                recommendation["curveSettings"]=measuredCurve;
                recommendation["kp"]=0.55;recommendation["ki"]=0;
                recommendation["kd"]=std::stod(ini.get("Automation","trial_kd","0"));
                recommendation["kind"]=mouse.at("kind");
            }
            checkTrialStop(cancel);
            auto report=PhoneTrial::arg("modelId",meta.at("modelId"));
            report["kind"]=mouse.at("kind");
            report["source"]=stability?"stability":"quick";
            report["score"]=recommendation.at("meanScore");
            report["rates"]=V::array();
            for(int rate:rates)report["rates"].push_back(rate);
            V params=PhoneTrial::arg("sens",best/100.0);
            params["kp"]=0.55;params["ki"]=0;
            params["kd"]=std::stod(ini.get("Automation","trial_kd","0"));
            params["range"]=1;params["outputMax"]=16;params["ramp"]=0;
            params["weightX"]=1;params["weightY"]=1;
            if(stability)for(auto key:{"curveMs","curveSoftness","curveBend"})params[key]=measuredCurve.at(key);
            report["params"]=params;
            bool stored=t.storeRecommendation(report);
            recommendation["report"]=report;
            recommendation["storedOnPhone"]=stored;
            record("recommendation",recommendation);
            notice(stored?L"建议已保存到手机「鼠标 → 模型与配置 → MCP 网关 → 调参结果」，尚未应用":L"手机未确认保存，建议已保留在电脑报告");
        }
        record(passed?"completed":"failed_checks");
        notice((passed?L"采集完成 ":L"存在异常 ")+folder.wstring());
        return passed?0:1;
    } catch(const std::exception& e){
        V fail=PhoneTrial::arg("error",e.what());
        fail["afterPhase"]=lastPhase;
        fail["elapsedMs"]=static_cast<long long>(GetTickCount64()-startedAt);
        if(auto stop=dynamic_cast<const TrialCancelled*>(&e))fail["cancelSource"]=stop->source;
        const auto restoreAt=GetTickCount64();
        bool ok=restoreTrial();fail["restored"]=ok;
        if(manageModel){
            fail["restoreAttempts"]=restoreAttempts;fail["originalModelId"]=originalId;
        }
        fail["restoreMs"]=static_cast<long long>(GetTickCount64()-restoreAt);
        if(raw && !traceAttempted)try{trace.finish(*raw);}catch(const std::exception& why){fail["traceError"]=why.what();}
        record("error",fail);notice((ok?L"中止 ":L"请检查手机恢复状态 ")+utf8ToWide(e.what()));
        return 2;
    }
}
}

#include "target_motion.h"
#include "tuner.h"
#include "tune_repeat.h"
#include "cross_validation.h"
#include "phone_trial.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>

namespace automation {
namespace {

json::Value paramsJson(const TuneParams& p) {
    json::Value value = json::Value::object();
    value["sens"] = p.sens;
    value["range"] = p.range;
    value["outputMax"] = p.outputMax;
    value["kp"] = p.kp;
    value["ki"] = p.ki;
    value["kd"] = p.kd;
    return value;
}

std::wstring wide(const std::string& text) {
    if (text.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.c_str(),
                                         static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), out.data(), size);
    return out;
}

} // namespace

Tuner::~Tuner() { stop(); }

bool Tuner::start(McpClient& phone, TargetScene& scene, const std::string& pattern,
                  int durationMs, Logger logger, std::string* error, bool paired, int measuredRate) {
    if(!validMotion(pattern)){
        if(error)*error="unknown target motion";
        return false;
    }
    if (running_) {
        if (error) *error = "tuner is already running";
        return false;
    }
    if (!phone.connected()) {
        if (error) *error = "phone MCP is not connected";
        return false;
    }
    if (!scene.visible()) {
        if (error) *error = "target scene is not visible";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        results_.clear();
        best_ = TuneRun{}; validation_=TuneRun{}; cross_=json::Value{};
        applied_ = false;
        storedOnPhone_ = false;
        error_.clear();
        pattern_ = pattern; paired_=paired; neutralGrid_=paired && measuredRate>=200;
        stableGrid_=paired && measuredRate>0 && measuredRate<240;
        durationMs_ = std::clamp(durationMs, pattern=="mixed"?6400:800, 15000);
        phase_ = "starting";
        progress_ = 0;
        total_ = 0;
    }
    if(thread_.joinable()) thread_.join();
    phone_ = &phone;
    scene_ = &scene;

    logger_ = std::move(logger);
    stopping_ = false;
    running_ = true;
    thread_ = std::thread([this]() {
        try {
            run();
        } catch (const std::exception& error) {
            std::lock_guard<std::mutex> lock(mutex_);
            phase_ = "failed";
            error_ = error.what();
            running_ = false;
            log(L"[调参] 异常：" + wide(error.what()));
        } catch (...) {
            std::lock_guard<std::mutex> lock(mutex_);
            phase_ = "failed";
            error_ = "unknown exception";
            running_ = false;
            log(L"[调参] 未知异常");
        }
    });
    return true;
}

void Tuner::stop() {
    stopping_ = true;
    if (thread_.joinable()) thread_.join();
    running_ = false;
}

void Tuner::log(const std::wstring& text) {
    {
        std::ofstream file("tuner.log", std::ios::app);
        if (file) {
            const int need = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, nullptr, 0, nullptr, nullptr);
            if (need > 1) {
                std::string line(static_cast<std::size_t>(need), '\0');
                WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, line.data(), need, nullptr, nullptr);
                line.pop_back();
                file << line << "\n";
            }
        }
    }
    if (logger_) logger_(text);
}

bool Tuner::setParams(const TuneParams& params, std::string* error) {
    auto set = [&](const char* key, double value) {
        if(stopping_ || !scene_->visible()){*error="stopped";return false;}
        json::Value args = json::Value::object();
        args["key"] = key;
        args["value"] = value;
        args["temporaryTune"]=true;
        auto reply=phone_->callJson("config_set", args, error);
        if(!error->empty())return false;
        if(std::abs(reply.at("value").asDouble(-9999)-value)>1e-5){
            *error=std::string("phone did not confirm ")+key;
            return false;
        }
        return true;
    };
    return set("sens", params.sens) && set("range", params.range) &&
           set("outputMax", params.outputMax) && set("kp", params.kp) &&
           set("ki", params.ki) && set("kd", params.kd);
}

bool Tuner::measure(TuneRun& run, int durationMs, std::string* error, bool mirror) {
    if(stopping_ || !scene_->visible()){*error="stopped";return false;}
    scene_->setMotion("static",0,1);
    scene_->resetCamera();
    for(int i=0;i<25;++i){
        if(stopping_ || !scene_->visible()){*error="stopped";return false;}
        Sleep(10);
    }
    long long lastSequence=-1;
    ULONGLONG previousProbe=0;
    auto fresh=[&](){
        if(stopping_ || !scene_->visible()){*error="stopped";return false;}
        auto snapshot=phone_->callJson("stream_snapshot",PhoneTrial::arg("trialId",trialId_),error);
        if(!error->empty()){abortTrial_=true;return false;}
        auto age=snapshot.at("frameDetectionAgeMs").asInt(-1);
        ++run.probes;
        const auto stream=snapshot.at("detectionStream").asInt(-1);
        const auto model=snapshot.at("detectionModel").asInt(-1);
        const auto sequence=snapshot.at("frameSequence").asInt(-1);
        if(snapshot.at("buttonStamp").asInt(-1)!=buttonStamp_){
            abortTrial_=true;
            *error="physical button changed or mouse reconnected";
            return false;
        }
        if(!snapshot.at("trialRenewed").asBool()){
            abortTrial_=true;
            *error="trial expired, output stopped";
            return false;
        }
        if(!snapshot.at("mouseOnline").asBool() || !snapshot.at("mouseOutput").asBool()
           || snapshot.at("mouseKind").asString()!=expectedKind_ || snapshot.at("mouseButtons").asInt(-1)!=0){
            abortTrial_=true;
            *error="mouse offline, output inactive, device changed or physical button held";
            return false;
        }
        if(stream<0 || model<0 || !snapshot.at("frameSequence").isNumber() ||
           (run.probes>1 && sequence==lastSequence && GetTickCount64()-previousProbe>=100) ||
           (stream_>=0 && (stream!=stream_ || model!=model_))){
            abortTrial_=true;
            *error="frozen detection or model/stream changed";
            return false;
        }
        stream_=stream;model_=model;lastSequence=sequence;previousProbe=GetTickCount64();
        if(!snapshot.at("receiving").asBool() || snapshot.at("inference").asString()!="READY" ||
           snapshot.at("frameDetectionCount").asInt()<=0 || age<0 || age>250){
            *error="no fresh detection";return false;
        }
        return true;
    };
    if(!fresh())return false;
    const bool mixed=pattern_=="mixed";
    // Leave mirror validation at its historical rate. Interleave four
    // 20 ms tracks for the search so crossing and effort keep their horizon.
    const bool dense=mixed && immediateMakcu_ && !mirror;
    struct Track {double dx=0,dy=0; LONG x=0,y=0; bool seen=false;};
    Track tracks[4]{};
    const POINT origin=scene_->worldCenter();
    double baseX=0,baseY=0,sseX=0,sseY=0;
    scene_->setMotion(mirror ? "mixedMirror" : pattern_,44,mixed ? 1000.0/durationMs : .75);
    std::vector<double> perStage[8];
    const ULONGLONG started = GetTickCount64();
    auto nextProbe=started+400;
    std::vector<double> errors;
    double effort=0;
    errors.reserve(durationMs/(dense?5:20)+1);
    if(mixed)for(auto& samples:perStage)samples.reserve(durationMs/(dense?40:160)+8);
    while (GetTickCount64() - started < static_cast<ULONGLONG>(durationMs)) {
        if (stopping_ || !scene_->visible()) { *error = "stopped"; return false; }
        if(GetTickCount64()>=nextProbe){
            if(!fresh())return false;
            if(GetTickCount64()-started >= static_cast<ULONGLONG>(durationMs))break;
            nextProbe=GetTickCount64()+400;
        }
        POINT cursor{};
        if(!GetCursorPos(&cursor)){*error="cursor unavailable";abortTrial_=true;return false;}
        POINT world{},screen{}; int elapsed=-1,stage=-1;
        scene_->sampleMotion(world,screen,elapsed,&stage);
        if(elapsed<0){Sleep(2);continue;}
        if(mixed && (stage<0 || stage>7)){*error="motion interrupted";return false;}
        const double dx = static_cast<double>(world.x - cursor.x);
        const double dy = static_cast<double>(world.y - cursor.y);
        if(mixed){
            const double x=double(world.x)-origin.x, y=double(world.y)-origin.y;
            baseX+=x*x; baseY+=y*y;
            sseX+=dx*dx; sseY+=dy*dy;
        }
        auto& prev=tracks[dense ? errors.size()%4 : 0];
        if(prev.seen){
            if(prev.dx*dx<0)run.overshoot=std::max(run.overshoot,std::abs(dx));
            if(prev.dy*dy<0)run.overshoot=std::max(run.overshoot,std::abs(dy));
            effort+=std::hypot(cursor.x-prev.x,cursor.y-prev.y);
        }
        prev={dx,dy,cursor.x,cursor.y,true};
        errors.push_back(std::hypot(dx,dy));
        if(mixed)perStage[stage].push_back(errors.back());
        Sleep(dense ? 5 : 20);
    }
    if(!fresh())return false;
    if (errors.size()<static_cast<size_t>(durationMs/40)) {
        *error = "insufficient cursor samples";
        return false;
    }
    if(mixed && effort<1.){*error="no cursor feedback";abortTrial_=true;return false;}
    if(mixed)for(int k=0;k<8;++k){
        auto& v=perStage[k];
        run.stageCount[k]=static_cast<int>(v.size());
        if(v.size()<static_cast<size_t>(durationMs/(dense?80:320))){
            *error=std::string("insufficient samples: ")+std::string(stages[k]);
            return false;
        }
        std::sort(v.begin(),v.end());
        run.stageP95[k]=v[v.size()-1-v.size()/20];
        if(immediateMakcu_)run.stageTail[k]=sceneTail(v);
        run.worstStage=std::max(run.worstStage,run.stageP95[k]);
    }
    if(mixed){
        run.gainX=baseX>0 ? 1.-sseX/baseX : 0.;
        run.gainY=baseY>0 ? 1.-sseY/baseY : 0.;
    }
    std::sort(errors.begin(), errors.end());
    double sum = 0;
    for (double value : errors) sum += value;
    run.meanError = sum / errors.size();
    run.p95Error = errors[static_cast<std::size_t>(std::ceil(errors.size() * 0.95))-1];
    run.samples = static_cast<int>(errors.size());
    run.effort = effort / std::max(1, run.samples);
    run.score = 0.2 * run.worstStage + run.meanError + 0.3 * run.p95Error + 0.15 * run.overshoot + 0.02 * run.effort;
    // Penalize wall outliers only for immediate MAKCU. Keep this separate
    // from candidate generation so mirror validation sees the same objective.
    if(mixed && immediateMakcu_)
        run.score+=.42*std::max(0.,run.stageP95[7]-6.)+.35*std::max(0.,run.p95Error-4.);
    if(mixed && (expectedKind_=="kmbox" || immediateMakcu_)){
        // Prioritize fast lateral and airborne motion without sacrificing hold stability.
        run.score+=.12*(run.stageP95[4]+run.stageP95[5]+run.stageP95[6])+.25*run.stageP95[0]
                   +.55*run.stageP95[6]+.38*std::max(0.,run.overshoot-4.)+.8*run.p95Error;
    }
    return true;
}

void Tuner::run() {
    log(L"[调参] 线程启动");
    std::string error;
    PhoneTrial trial(*phone_);
    trial.verifySettings=true;
    trial.temporaryTune=true;
    auto state=trial.call("app_status");
    if(state.at("followAxis").asInt()!=0)
        throw std::runtime_error("请先在手机「鼠标 → 瞄准设置 → 跟随方向」选择双轴，再试调");
    if(!state.at("inference").at("running").asBool() || !state.at("mouse").at("connected").asBool()
        || state.at("mouse").at("output").asBool() || trial.read("trigger").asBool())
        throw std::runtime_error("请先连接盒子，关闭鼠标输出和扳机，确认手机已接收画面并启动推理");
    for(const char* k: {"sens","range","outputMax","kp","ki","kd"}) trial.original[k]=trial.read(k);
    trial.set("key",0); trial.set("category",-1); trial.set("automaticAim",true);
    trial.set("profiles","[]");
    trial.set("lead",false);trial.set("recoil",false);
    auto mouse=trial.call("mouse_status");
    if(mouse.at("buttons").asInt(-1)!=0)throw std::runtime_error("physical button held");
    buttonStamp_=mouse.at("buttonStamp").asInt(-1);
    if(mouse.at("trialLeaseMs").asInt()!=1000)throw std::runtime_error("update phone for guarded tuning");
    if(buttonStamp_<0)throw std::runtime_error("phone lacks physical input history");
    auto kind=mouse.at("kind").asString();
    if(kind!="kmbox" && kind!="makcu")throw std::runtime_error("unknown mouse type");
    expectedKind_=kind;
    immediateMakcu_=kind=="makcu" && mouse.at("makcuImmediate").asBool(false);
    stream_=model_=-1;
    abortTrial_=false;
    bool km=kind=="kmbox";
    bool complete=true;
    if(stopping_ || !scene_->visible())throw std::runtime_error("target closed");
    std::vector<TuneParams> candidates;
    // Sweep effective gain first. Repeated caps are indistinguishable on low-gain runs.
    const bool dynamicGrid=(km || immediateMakcu_) && pattern_=="mixed";
    if(dynamicGrid && immediateMakcu_){
        // Keep one reference at the former ceiling. Probe gain before refining
        // the output cap, so small movements do not consume three identical runs.
        for(double gain:{.3,.9,1.15,1.05,1.,1.1,1.2}){
            TuneParams p;
            p.range=.7; p.sens=gain; p.outputMax=8; p.kp=.8; p.kd=0;
            candidates.push_back(p);
        }
    }else if(dynamicGrid){
        // Preserve a low-gain fallback. Spend two passes on the gap between
        // the high-gain 6 and 8 count caps without extending the trial.
        for(double sens:{.15,.95,1.1,1.05,.9,1.,1.2}){
            TuneParams p;
            p.range=.7; p.sens=sens; p.outputMax=(sens==.95 || sens==1.1) ? 7 : 8; p.kp=.8; p.kd=0;
            candidates.push_back(p);
        }
    }else for (double sens : {0.1, 0.2, 0.3}) {
        for (double output : {8.0, 16.0, 24.0}) {
            TuneParams p;
            p.sens=sens; p.range=.7; p.outputMax=output;
            p.kd=km ? 0. : .012;
            candidates.push_back(p);
        }
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        total_=static_cast<int>(candidates.size())+(dynamicGrid?10:8);
        phase_="running";
    }

    TuneRun best;
    auto evaluate=[&](TuneParams p){
        if(stopping_ || abortTrial_)return;
        TuneRun run;
        run.params=p;
        error.clear();
        if(trial.output)trial.enable(false);
        if(!setParams(p,&error))abortTrial_=true;
        else if(!stopping_ && scene_->visible()){
            trialId_=trial.startGuarded(buttonStamp_);
            run.ok=measure(run,durationMs_,&error);
        }
        if(!run.ok){
            run.error=error;
            complete=false;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        results_.push_back(run);
        progress_=static_cast<int>(results_.size());
        if(!run.ok)error_=error;
        if(run.ok && (!best.ok || run.score<best.score)) best=run;
    };
    if(paired_){
        // Re-evaluate exactly the same grid in reverse, including every refinement.
        // The first pass can adapt the grid, the return pass cannot change it.
        std::lock_guard<std::mutex> lock(mutex_);
        total_=2*(total_-((immediateMakcu_ && dynamicGrid)?2:0));
        phase_="forward";
    }
    for(auto p:candidates) evaluate(p);
    const bool repeatGrid=immediateMakcu_ && dynamicGrid;
    // Freeze the center for each pair. Equal scores retain the earlier setting.
    auto refine=[&](double TuneParams::*field,double a,double b){
        if(stopping_ || !best.ok)return;
        auto p=best.params;
        // Only change one controller term at a time in the repeat grid.
        // Carrying a noisy earlier winner into Ki and Kd makes two sessions
        // test different combinations even before the repeat pass.
        if(repeatGrid){
            p.sens=1.10; p.outputMax=7.; p.range=.7;
            p.kp=.8; p.ki=0.; p.kd=0.;
        }
        for(double value:{a,b}){
            p.*field=value;
            evaluate(p);
        }
    };
    if(dynamicGrid && !immediateMakcu_ && best.ok && !stopping_) {
        auto paired=best.params;
        paired.outputMax=6.;
        evaluate(paired);
        paired.sens=paired.sens<1.2 ? 1.2 : 1.1;
        evaluate(paired);
    }
    // Reserve the last two trials for fresh samples from distinct finalists.
    if(repeatGrid && best.ok && !stopping_){
        for(double gain:{1.10,1.15}){
            TuneParams pair;
            pair.sens=gain; pair.outputMax=7.; pair.range=.7; pair.kp=.8; pair.kd=0.;
            evaluate(pair);
        }
    } else refine(&TuneParams::range,.4,1.);
    refine(&TuneParams::kp,dynamicGrid?.72:.4,dynamicGrid?.88:.8);
    refine(&TuneParams::ki,.005,.01);
    // Large derivative steps amplify pixel quantization at high polling rates.
    if(immediateMakcu_ && dynamicGrid) refine(&TuneParams::kd,.001,.002);
    else refine(&TuneParams::kd,dynamicGrid?.002:(km?.006:0.),dynamicGrid?.004:.024);

    auto finishScore=[&](TuneRun& run){
        run.score+=std::max(0.,run.overshoot-5.)+1.4*std::max(0.,run.p95Error-6.);
        if(repeatGrid){
            // Keep raw P95 guardrails. Both weak scenes count even when
            // the other has a larger outlier.
            run.score+=.85*std::max(0.,run.p95Error-4.25)
                      +.85*std::max(0.,run.stageP95[6]-5.)
                      +1.10*std::max(0.,run.stageP95[7]-7.)
                      +.45*run.stageTail[6]+.55*run.stageTail[7];
        }
    };
    if(dynamicGrid && complete && best.ok && !stopping_){
        std::lock_guard<std::mutex> lock(mutex_);
        best=TuneRun{};
        for(auto& run:results_){
            finishScore(run);
            if(!best.ok || run.score<best.score)best=run;
        }
    }
    if(paired_ && complete && best.ok && !stopping_){
        auto forward=results();
        if(forward.empty())throw std::runtime_error("empty candidate grid");
        {
            std::lock_guard<std::mutex> lock(mutex_);
            phase_="reverse";
            total_=static_cast<int>(2*forward.size());
        }
        for(auto i=forward.rbegin();i!=forward.rend() && complete && !stopping_;++i)
            evaluate(i->params);
        std::lock_guard<std::mutex> lock(mutex_);
        best=TuneRun{};
        if(complete && results_.size()==2*forward.size()){
            double lowest=0;
            for(std::size_t i=0;i<forward.size();++i){
                auto& a=results_[i];
                auto& b=results_[results_.size()-1-i];
                if(!a.ok || !b.ok || paramsJson(a.params).dump()!=paramsJson(b.params).dump())
                    throw std::runtime_error("candidate pairing failed");
                if(dynamicGrid)finishScore(b);
                auto cost=repeatCost(a.score,b.score);
                a.repeatScore=b.repeatScore=cost;
                if(a.gainX<=0 || a.gainY<=0 || b.gainX<=0 || b.gainY<=0)continue;
                if(!best.ok || cost<lowest){
                    lowest=cost;
                    best=a.score>=b.score?a:b;
                }
            }
        }else complete=false;
    }else if(repeatGrid && complete && best.ok && !stopping_){
        // Retest a stable baseline and the strongest alternative. Never
        // carry state from another user's session or another frame rate.
        std::size_t first=15,second=15;
        TuneParams left,right;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if(results_.size()!=15)throw std::runtime_error("incomplete shortlist");
            for(std::size_t i=0;i<15;++i){
                const auto& p=results_[i].params;
                if(p.sens==1.10 && p.outputMax==7. && p.range==.7 &&
                   p.kp==.8 && p.ki==.01 && p.kd==0.)first=i;
                else if(second==15 || results_[i].score<results_[second].score)second=i;
            }
            if(first==15 || second==15)throw std::runtime_error("missing reference");
            left=results_[second].params;
            right=results_[first].params;
        }
        evaluate(left);
        if(complete)evaluate(right);
        std::lock_guard<std::mutex> lock(mutex_);
        if(complete && !stopping_ && results_.size()==17){
            auto merge=[&](std::size_t original,std::size_t repeated){
                auto& a=results_[original];
                auto& b=results_[repeated];
                finishScore(b);
                a.repeatScore=b.repeatScore=repeatCost(a.score,b.score);
                // Report one real observation, conservatively the worse score.
                return a.score>=b.score ? a : b;
            };
            best=merge(first,16);
            auto other=merge(second,15);
            auto holds=[&](auto metric){
                return std::max(metric(results_[second]),metric(results_[15])) <=
                       std::max(metric(results_[first]),metric(results_[16]));
            };
            // Paired candidate score spread across batches 159/160 (84
            // pairs excluding low-gain calibration): median 2.6623.
            // Reject an isolated good pass and protect mean tracking too.
            if(other.repeatScore+2.66<best.repeatScore &&
               results_[second].score<results_[first].score &&
               results_[15].score<results_[16].score &&
               results_[second].p95Error+results_[15].p95Error<=
                   results_[first].p95Error+results_[16].p95Error &&
               holds([](const auto& r){return r.p95Error;}) &&
               holds([](const auto& r){return r.overshoot;}) &&
               holds([](const auto& r){return r.stageP95[6];}) &&
               holds([](const auto& r){return r.stageP95[7];}))best=other;
        }else complete=false;
    }

    if(paired_ && complete && best.ok && !stopping_){
        using V=json::Value;
        auto paired=results();
        auto n=paired.size()/2;
        std::vector<CrossRow> grid;
        auto track=[](CrossRow& row,const TuneRun& r){
            row.eligible=row.eligible && r.ok && r.gainX>0 && r.gainY>0;
            row.tail=std::max(row.tail,r.p95Error);
            row.over=std::max(row.over,r.overshoot);
            row.fly=std::max(row.fly,r.stageP95[6]);
            row.wall=std::max(row.wall,r.stageP95[7]);
        };
        for(std::size_t i=0;i<n;++i){
            auto& a=paired[i];auto& b=paired[paired.size()-1-i];
            auto& p=a.params;
            CrossRow row;
            row.index=i;row.values={p.sens,p.range,p.outputMax,p.kp,p.ki,p.kd};
            row.cost=a.repeatScore;row.spread=std::abs(a.score-b.score);
            track(row,a);track(row,b);grid.push_back(row);
        }
        auto finals=shortlist(grid,neutralGrid_ && immediateMakcu_);
        const bool stable=stableGrid_ && immediateMakcu_ && dynamicGrid;
        if(stable)includeReference(finals,grid,neutralGrid_?1.:1.05);
        using Peaks=std::array<std::array<double,6>,4>;
        std::vector<Peaks> peaks(finals.size());
        auto observe=[&](std::size_t j,std::size_t slot,const TuneRun& run){
            peaks[j][0][slot]=run.p95Error; peaks[j][1][slot]=run.overshoot;
            peaks[j][2][slot]=run.stageP95[6]; peaks[j][3][slot]=run.stageP95[7];
        };
        V audit=V::object();
        V tests=V::array();
        std::vector<std::array<double,4>> observations(finals.size());
        {
            std::lock_guard<std::mutex> lock(mutex_);
            total_=static_cast<int>(paired.size()+4*finals.size());
            phase_="cross";
        }
        for(std::size_t k=0;k<4*finals.size();++k){
            if(stopping_ || !scene_->visible())throw std::runtime_error("stopped");
            const auto round=k/finals.size(), pos=k%finals.size();
            const auto j=round%2?finals.size()-1-pos:pos;
            const bool mirrored=round!=2;
            auto& row=finals[j];
            TuneRun run;
            run.params=paired[row.index].params;
            if(trial.output)trial.enable(false);
            error.clear();
            if(!setParams(run.params,&error))throw std::runtime_error(error);
            if(stopping_)throw std::runtime_error("stopped");
            trialId_=trial.startGuarded(buttonStamp_);
            if(!measure(run,durationMs_,&error,mirrored))throw std::runtime_error(error);
            run.ok=true;
            if(dynamicGrid)finishScore(run);
            track(row,run);
            if(stable){
                observe(j,round,run);
                if(round==3){
                    observe(j,4,paired[row.index]);
                    observe(j,5,paired[paired.size()-1-row.index]);
                    row.tail=cappedPeak(peaks[j][0],.5);
                    row.over=cappedPeak(peaks[j][1],3.);
                    row.fly=cappedPeak(peaks[j][2],.5);
                    row.wall=cappedPeak(peaks[j][3],.5);
                }
            }
            auto& obsScores=observations[j];
            obsScores[round]=run.score;
            if(round==3){
                const auto normal=middle({paired[row.index].score,paired[paired.size()-1-row.index].score,obsScores[2]});
                const auto reverse=middle({obsScores[0],obsScores[1],obsScores[3]});
                // A single pause must not decide a six-run vote. Keep all maxima for the safety gates.
                row.spread=middle({std::abs(paired[row.index].score-normal),std::abs(paired[paired.size()-1-row.index].score-normal),
                    std::abs(obsScores[2]-normal),std::abs(obsScores[0]-reverse),std::abs(obsScores[1]-reverse),std::abs(obsScores[3]-reverse)})*2;
                row.cost=repeatCost(normal,reverse);
            }
            V obs=PhoneTrial::arg("candidate",static_cast<int>(row.index+1));
            obs["mirrored"]=mirrored;obs["score"]=run.score;obs["gainX"]=run.gainX;obs["gainY"]=run.gainY;
            obs["p95"]=run.p95Error;obs["over"]=run.overshoot;
            obs["fly"]=run.stageP95[6];obs["wall"]=run.stageP95[7];
            V counts=V::array();
            for(int count:run.stageCount)counts.push_back(count);
            obs["samples"]=counts;tests.push_back(obs);
            std::lock_guard<std::mutex> lock(mutex_);
            ++progress_;
        }
        double margin=0;
        auto pick=selectCross(finals,margin,!stable && !neutralGrid_ && immediateMakcu_);
        audit["stableGrid"]=stable;
        audit["neutralGrid"]=neutralGrid_ && immediateMakcu_;
        best=paired[pick.index];
        auto& other=paired[paired.size()-1-pick.index];
        if(other.score>best.score)best=other;
        best.repeatScore=pick.cost;
        audit["tests"]=tests;audit["margin"]=margin;
        audit["winner"]=static_cast<int>(pick.index+1);
        audit["cost"]=pick.cost;
        std::lock_guard<std::mutex> lock(mutex_);
        cross_=audit;
    }
    TuneRun validation;
    if(pattern_=="mixed" && complete && best.ok && !stopping_){
        {
            std::lock_guard<std::mutex> lock(mutex_);
            phase_="validating";
        }
        validation.params=best.params;
        error.clear();
        if(trial.output)trial.enable(false);
        if(setParams(best.params,&error) && !stopping_ && scene_->visible()){
            trialId_=trial.startGuarded(buttonStamp_);
            validation.ok=measure(validation,durationMs_,&error,true);
        }
        if(validation.ok && (best.gainX<=0 || best.gainY<=0 ||
                             validation.gainX<=0 || validation.gainY<=0)){
            validation.ok=false;
            error="tracking must improve both axes over stationary cursor in both directions";
        }
        if(!validation.ok){
            validation.error=error;
            complete=false;
        }
    }
    if(!trial.restore()) throw std::runtime_error("restore failed, check phone");
    const bool cancelled=stopping_.load();
    bool stored=false;
    if(!paired_ && best.ok && complete && !cancelled){
        auto report=PhoneTrial::arg("modelId",state.at("model").at("activeId"));
        report["kind"]=kind;
        report["source"]="grid";
        report["score"]=best.score;
        report["params"]=paramsJson(best.params);
        stored=trial.storeRecommendation(report);
        log(stored?L"[调参] 已存入手机调参结果，尚未应用":L"[调参] 手机未确认保存，请查看电脑结果");
    }

    scene_->setMotion("static",0,1);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if(!paired_)progress_=static_cast<int>(results_.size());
        validation_=validation;
        if(!validation.error.empty())error_=validation.error;
        storedOnPhone_=stored;
        best_ = cancelled ? TuneRun{} : best;
        applied_ = false;
        phase_ = cancelled ? "stopped" : !best.ok ? "failed" : complete ? "done" : "partial";
        if (!best.ok && error_.empty()) error_ = error.empty() ? "no successful run" : error;
    }
    if(cancelled)log(L"[调参] 已停止，未发送结果");
    else if(!best.ok)log(L"[调参] 未得到有效结果，请检查画面和目标识别");
    else if(!complete)log(L"[调参] 部分测试未通过，结果仅供电脑查看，未发送到手机");
    running_ = false;
    stopping_ = false;
}

json::Value Tuner::status() const {
    std::lock_guard<std::mutex> lock(mutex_);
    json::Value body = json::Value::object();
    body["running"] = running_.load();
    body["phase"] = phase_;
    body["error"] = error_;
    body["pattern"]=pattern_; body["durationMs"]=durationMs_;
    body["progress"] = progress_;
    body["total"] = total_;
    body["best"] = paramsJson(best_.params);
    body["overshoot"]=best_.overshoot;
    body["bestScore"] = best_.score;
    if(best_.repeatScore>=0){
        body["bestRepeatScore"]=best_.repeatScore;
        body["repeatPolicy"]=paired_?(cross_.at("stableGrid").asBool()?"cross-grid-v7":"cross-grid-v5"):"reference-v2";
        if(paired_)body["cross"]=cross_;
        if(!paired_)body["repeatMargin"]=2.66;
    }
    if(pattern_=="mixed"){
        body["mirrorOk"]=validation_.ok;
        body["mirrorGainX"]=validation_.gainX;
        body["mirrorGainY"]=validation_.gainY;
        body["mirrorSamples"]=validation_.samples;
        if(validation_.ok){
            body["mirrorP95Error"]=validation_.p95Error;
            body["mirrorFlyP95"]=validation_.stageP95[6];
            body["mirrorWallP95"]=validation_.stageP95[7];
        }
    }
    body["bestOk"] = best_.ok;
    body["applied"] = applied_;
    body["storedOnPhone"]=storedOnPhone_;
    body["recommendationReady"]=phase_=="done";
    body["bestMeanError"] = best_.meanError;
    body["bestP95Error"] = best_.p95Error;
    json::Value list = json::Value::array();
    for (const TuneRun& run : results_) {
        json::Value item = json::Value::object();
        item["params"] = paramsJson(run.params);
        item["ok"] = run.ok;
        item["error"] = run.error;
        item["samples"]=run.samples;item["probes"]=run.probes;
        if(pattern_=="mixed"){
            auto metrics=json::Value::object();
            for(int k=0;k<8;++k){
                auto part=json::Value::object();
                part["samples"]=run.stageCount[k];part["p95Error"]=run.stageP95[k];
                metrics[std::string(stages[k])]=part;
            }
            item["gainX"]=run.gainX;item["gainY"]=run.gainY;
            item["scenes"]=metrics;item["worstP95"]=run.worstStage;
            if(immediateMakcu_){
                item["flyTail"]=run.stageTail[6];
                item["wallTail"]=run.stageTail[7];
            }
        }
        if(pattern_=="mixed" && immediateMakcu_)item["sampleSleepMs"]=5;
        item["score"] = run.score;
        if(run.repeatScore>=0)item["repeatScore"]=run.repeatScore;
        item["meanError"] = run.meanError;
        item["p95Error"] = run.p95Error;
        item["overshoot"] = run.overshoot;
        item["effort"] = run.effort;
        list.push_back(std::move(item));
    }
    body["results"] = list;
    return body;
}

std::vector<TuneRun> Tuner::results() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return results_;
}

} // namespace automation

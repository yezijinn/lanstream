#include "tuner.h"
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
                  int durationMs, Logger logger, std::string* error) {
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
        best_ = TuneRun{};
        applied_ = false;
        storedOnPhone_ = false;
        error_.clear();
        phase_ = "starting";
        progress_ = 0;
        total_ = 0;
    }
    if(thread_.joinable()) thread_.join();
    phone_ = &phone;
    scene_ = &scene;
    pattern_ = pattern;
    durationMs_ = std::clamp(durationMs, 800, 15000);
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
                std::string line(static_cast<std::size_t>(need - 1), '\0');
                WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, line.data(), need, nullptr, nullptr);
                file << line << "\n";
            }
        }
    }
    if (logger_) logger_(text);
}

bool Tuner::setParams(const TuneParams& params, std::string* error) {
    auto set = [&](const char* key, double value) {
        json::Value args = json::Value::object();
        args["key"] = key;
        args["value"] = value;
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

bool Tuner::measure(TuneRun& run, int durationMs, std::string* error) {
    scene_->resetCamera();
    Sleep(250);
    auto fresh=[&](){
        if(stopping_ || !scene_->visible()){*error="stopped";return false;}
        auto snapshot=phone_->callJson("stream_snapshot",json::Value::object(),error);
        if(!error->empty())return false;
        auto age=snapshot.at("frameDetectionAgeMs").asInt(-1);
        ++run.probes;
        if(!snapshot.at("receiving").asBool() || snapshot.at("inference").asString()!="READY" ||
           snapshot.at("frameDetectionCount").asInt()<=0 || age<0 || age>250){
            *error="no fresh detection";return false;
        }
        return true;
    };
    if(!fresh())return false;
    const ULONGLONG started = GetTickCount64();
    auto nextProbe=started+400;
    std::vector<double> errors;
    double previousX = 0, previousY = 0;
    bool havePrevious = false;
    double effort = 0, previousDx = 0;
    while (GetTickCount64() - started < static_cast<ULONGLONG>(durationMs)) {
        if (stopping_ || !scene_->visible()) { *error = "stopped"; return false; }
        POINT cursor{};
        if(!GetCursorPos(&cursor)){*error="cursor unavailable";return false;}
        if(GetTickCount64()>=nextProbe){
            if(!fresh())return false;
            nextProbe=GetTickCount64()+400;
        }
        const POINT world = scene_->worldCenter();
        const double dx = static_cast<double>(world.x - cursor.x);
        const double dy = static_cast<double>(world.y - cursor.y);
        if(havePrevious && previousDx*dx<0) run.overshoot=std::max(run.overshoot,std::abs(dx));
        previousDx=dx;
        errors.push_back(std::hypot(dx, dy));
        if (havePrevious) effort += std::hypot(cursor.x - previousX, cursor.y - previousY);
        previousX = cursor.x;
        previousY = cursor.y;
        havePrevious = true;
        Sleep(20);
    }
    if(!fresh())return false;
    if (errors.size()<static_cast<size_t>(durationMs/40)) {
        *error = "insufficient cursor samples";
        return false;
    }
    std::sort(errors.begin(), errors.end());
    double sum = 0;
    for (double value : errors) sum += value;
    run.meanError = sum / errors.size();
    run.p95Error = errors[static_cast<std::size_t>(std::ceil(errors.size() * 0.95))-1];
    run.samples = static_cast<int>(errors.size());
    run.effort = effort / std::max(1, run.samples);
    run.score = run.meanError + 0.3 * run.p95Error + 0.15 * run.overshoot + 0.02 * run.effort;
    return true;
}

void Tuner::run() {
    log(L"[调参] 线程启动");
    std::string error;
    PhoneTrial trial(*phone_);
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
    auto kind=trial.call("mouse_status").at("kind").asString();
    if(kind!="kmbox" && kind!="makcu")throw std::runtime_error("unknown mouse type");
    bool km=kind=="kmbox";
    bool complete=true;
    if(stopping_ || !scene_->visible())throw std::runtime_error("target closed");
    trial.enable(true);
    std::vector<TuneParams> candidates;
    for (double sens : {0.1, 0.2, 0.3}) {
        for (double range : {0.4, 0.7, 1.0}) {
            for (double output : {8.0, 16.0, 24.0}) {
                TuneParams params;
                params.sens = sens;
                params.range = range;
                params.outputMax = output;
                if(km) params.kd=0;
                candidates.push_back(params);
            }
        }
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        total_ = static_cast<int>(candidates.size()) + 2;
        phase_ = "running";
    }

    TuneRun best;
    best.score = 1e9;
    for (std::size_t i = 0; i < candidates.size() && !stopping_; ++i) {
        TuneRun run;
        run.params = candidates[i];
        {
            std::lock_guard<std::mutex> lock(mutex_);
            progress_ = static_cast<int>(i);
            error_.clear();
        }
        log(L"[调参] " + std::to_wstring(i + 1) + L"/" +
            std::to_wstring(candidates.size()) + L" 灵敏度=" +
            std::to_wstring(run.params.sens).substr(0, 4) + L" 半径=" +
            std::to_wstring(run.params.range).substr(0, 4) + L" 上限=" +
            std::to_wstring(static_cast<int>(run.params.outputMax)));
        error.clear();
        scene_->setMotion(pattern_, 44, 0.75);
        log(L"[调参] 设置参数 " + std::to_wstring(i + 1));
        if (!setParams(run.params, &error) || !measure(run, durationMs_, &error)) {
            run.error = error;
            run.ok = false;
            complete=false;
        } else {
            run.ok = true;
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            results_.push_back(run);
            if (run.ok && run.score < best.score) best = run;
        }
    }

    if (!stopping_ && best.ok) {
        // One refinement around the best gain.
        for (double kp : {0.4, 0.8}) {
            TuneRun run;
            if(stopping_) break;
            error.clear();
            run.params = best.params;
            run.params.kp = kp;
            run.ok=setParams(run.params, &error) && measure(run, durationMs_, &error);
            if(!run.ok){run.error=error;complete=false;}
            std::lock_guard<std::mutex> lock(mutex_);
            results_.push_back(run);
            if(run.ok && run.score < best.score)best=run;
        }
    }

    if(!trial.restore()) throw std::runtime_error("restore failed, check phone");
    const bool cancelled=stopping_.load();
    bool stored=false;
    if(best.ok && complete && !cancelled){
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
        progress_=static_cast<int>(results_.size());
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
    body["progress"] = progress_;
    body["total"] = total_;
    body["best"] = paramsJson(best_.params);
    body["overshoot"]=best_.overshoot;
    body["bestScore"] = best_.score;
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
        item["score"] = run.score;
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

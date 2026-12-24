#pragma once
#ifndef ETHER_STREAM_AUTOMATION_TUNER_H
#define ETHER_STREAM_AUTOMATION_TUNER_H

#include "mcp_client.h"
#include "target_scene.h"

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace automation {

struct TuneParams {
    double sens = 0.2;
    double range = 0.6;
    double outputMax = 16;
    double kp = 0.6;
    double ki = 0.0;
    double kd = 0.15;
};

struct TuneRun {
    TuneParams params;
    bool ok = false;
    std::string error;
    double meanError = 0;
    double p95Error = 0;
    double overshoot = 0;
    double effort = 0;
    double gainX=0, gainY=0;
    double score = 0;
    double repeatScore = -1;
    double stageTail[8]{};
    int samples = 0;
    int probes = 0;
    int stageCount[8]{};
    double stageP95[8]{}, worstStage=0;
};

// Closed-loop parameter search on the real phone model. The target window
// pans against physical cursor movement, so the phone controller sees a
// camera-like response instead of a static image.
class Tuner {
public:
    using Logger = std::function<void(const std::wstring&)>;

    Tuner() = default;
    ~Tuner();
    Tuner(const Tuner&) = delete;
    Tuner& operator=(const Tuner&) = delete;

    bool start(McpClient& phone, TargetScene& scene, const std::string& pattern,
               int durationMs, Logger logger, std::string* error = nullptr, bool paired=false, int measuredRate=0);
    void stop();
    void requestStop() { stopping_=true; }
    bool running() const { return running_; }
    json::Value status() const;
    std::vector<TuneRun> results() const;

private:
    void run();
    bool paired_=false, neutralGrid_=false, stableGrid_=false;
    bool measure(TuneRun& run, int durationMs, std::string* error, bool mirror=false);
    bool setParams(const TuneParams& params, std::string* error);
    void log(const std::wstring& text);

    McpClient* phone_ = nullptr;
    TargetScene* scene_ = nullptr;
    Logger logger_;
    std::string pattern_ = "drift";
    int durationMs_ = 2500;
    std::string expectedKind_;
    bool immediateMakcu_ = false;
    long long stream_=-1, model_=-1;
    bool abortTrial_=false;

    mutable std::mutex mutex_;
    std::atomic<bool> running_{false};
    std::atomic<bool> stopping_{false};
    bool applied_ = false;
    bool storedOnPhone_ = false;
    std::thread thread_;
    std::string phase_ = "idle";
    std::string error_;
    TuneRun best_, validation_;
    json::Value cross_;
    long long buttonStamp_=-1, trialId_=0;
    std::vector<TuneRun> results_;
    int progress_ = 0;
    int total_ = 0;
};

} // namespace automation

#endif

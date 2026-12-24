#pragma once
#ifndef ETHER_STREAM_AUTOMATION_TARGET_SCENE_H
#define ETHER_STREAM_AUTOMATION_TARGET_SCENE_H

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <atomic>
#include <chrono>
#include <future>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace automation {

// A small always-on-top window that shows a user supplied target image.
// The window pans opposite to physical cursor movement, which gives the
// phone controller a camera-like closed loop on a plain desktop.
std::vector<unsigned char> benchmarkCrop(const std::wstring& path, int side);

class TargetScene {
public:
    TargetScene() = default;
    void resetPaintStats() { maxPaintGapUs_=0; paints_=0; }
    long long paintGapUs() const { return maxPaintGapUs_.load(); }
    int paintCount() const { return paints_.load(); }
    ~TargetScene();
    TargetScene(const TargetScene&) = delete;
    TargetScene& operator=(const TargetScene&) = delete;

    bool open(const std::wstring& imagePath, std::string* error = nullptr);
    void close();
    bool visible() const { return visible_; }

    void setMotion(const std::string& pattern, double amplitude, double speed);
    void setCrop(int side) { windowSize_=side+40; fixedViewport_=true; }
    void setPanGain(double gain) { panGain_ = gain; }
    void resetCamera();
    void alignBitmap(POINT offset){
        std::lock_guard<std::mutex> lock(mutex_);
        alignment_=offset;
    }
    void setFeedback(std::function<POINT()> source) {
        std::lock_guard<std::mutex> lock(mutex_); feedback_=std::move(source);
    }

    // World target center on screen and its current on-screen center.
    POINT worldCenter() const;
    void sampleMotion(POINT& world, POINT& screen, int& elapsed, int* stage=nullptr) const {
        std::lock_guard<std::mutex> lock(mutex_);
        world=world_;screen=screen_;elapsed=sampleMs_; if(stage)*stage=stage_;
    }
    POINT screenCenter() const;
    RECT windowRect() const;
    SIZE imageSize() const { return {width_, height_}; }

private:
    POINT alignment_{};
    LONG paintMotionX_=0;
    static LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
    void run(std::promise<bool>& ready);
    void paint();
    void place();

    std::chrono::steady_clock::time_point motionStart_;
    int sampleMs_=-1, stage_=-1;
    int paintCut_=0,paintWall_=0;
    // Written on the scene thread only. Expose aggregates to throughput trials.
    long long lastPaintUs_ = 0;
    unsigned pulse_ = 0;
    std::atomic<long long> maxPaintGapUs_{0};
    std::atomic<int> paints_{0};
    std::atomic<HWND> hwnd_{nullptr};
    HDC memory_ = nullptr;
    HBITMAP bitmap_ = nullptr;
    void* pixels_ = nullptr;
    int width_ = 0;
    int height_ = 0;

    std::atomic<bool> visible_{false};
    std::atomic<bool> closing_{false};
    std::thread thread_;
    mutable std::mutex mutex_;
    std::string pattern_ = "static";
    double amplitude_ = 120;
    double speed_ = 1.0;
    std::atomic<double> panGain_{1.0};
    double phase_ = 0;
    int windowSize_=360;
    // Window capture follows the HWND, so moving the window cannot simulate motion.
    bool fixedViewport_=true;
    POINT paintOffset_{}; // Only the window thread reads and writes this.
    POINT base_{0, 0};
    std::function<POINT()> feedback_;
    POINT anchor_{0, 0};
    POINT world_{0, 0};
    POINT screen_{0, 0};
    ULONGLONG started_ = 0;
};

} // namespace automation

#endif

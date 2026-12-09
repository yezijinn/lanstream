#pragma once
#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>
#include "ndi_runtime.h"

class NdiReceive {
    struct Source { const char* name; const char* address; };
    struct Settings { Source source; int color, bandwidth; bool fields; const char* name; };
public:
    struct Frame {
        int width, height, fourcc, rateNumerator, rateDenominator;
        float aspect;
        int format;
        int64_t timecode;
        const uint8_t* data;
        int stride;
        const char* metadata;
        int64_t timestamp;
    };
    NdiReceive() = default;
    NdiReceive(const NdiReceive&) = delete;
    NdiReceive& operator=(const NdiReceive&) = delete;
    ~NdiReceive() {
        if (receiver_) closeReceiver_(receiver_);
        if (finder_) closeFinder_(finder_);
        if (destroy_) destroy_();
        if (dll_) FreeLibrary(dll_);
    }

    bool open() {
        DWORD error = ERROR_SUCCESS;
        dll_ = ndi_runtime::load(error);
        if (!dll_) {
            error_ = ndi_runtime::failure(error);
            return false;
        }
        auto initialize = function<bool(*)()>("NDIlib_initialize");
        auto destroy = function<void(*)()>("NDIlib_destroy");
        auto createFinder = function<void*(*)(const void*)>("NDIlib_find_create_v2");
        closeFinder_ = function<void(*)(void*)>("NDIlib_find_destroy");
        wait_ = function<bool(*)(void*,uint32_t)>("NDIlib_find_wait_for_sources");
        sources_ = function<const Source*(*)(void*,uint32_t*)>("NDIlib_find_get_current_sources");
        createReceiver_ = function<void*(*)(const Settings*)>("NDIlib_recv_create_v3");
        closeReceiver_ = function<void(*)(void*)>("NDIlib_recv_destroy");
        capture_ = function<int(*)(void*,Frame*,void*,void*,uint32_t)>("NDIlib_recv_capture_v3");
        free_ = function<void(*)(void*,const Frame*)>("NDIlib_recv_free_video_v2");
        if (!initialize || !destroy || !createFinder || !closeFinder_ || !wait_ || !sources_ ||
            !createReceiver_ || !closeReceiver_ || !capture_ || !free_) {
            error_ = "NDI Runtime 缺少接收接口。下一步：重新安装官方 NDI 6 x64 Runtime。";
            return false;
        }
        if (!initialize()) {
            error_ = "NDI Runtime 初始化失败。下一步：检查 Runtime 安装和处理器兼容性。";
            return false;
        }
        destroy_ = destroy;
        finder_ = createFinder(nullptr);
        if (!finder_) error_ = "无法创建 NDI 搜索器。下一步：关闭占用系统资源的程序后重试。";
        return finder_ != nullptr;
    }

    const std::string& error() const { return error_; }

    std::vector<std::string> discover(uint32_t timeout) {
        const auto deadline = GetTickCount64() + timeout;
        while (GetTickCount64() < deadline) wait_(finder_, 100);
        uint32_t count = 0;
        const Source* list = sources_(finder_, &count);
        std::vector<std::string> names;
        for (uint32_t i = 0; list && i < count; ++i)
            if (list[i].name) names.emplace_back(list[i].name);
        return names;
    }

    bool connect(const std::string& name) {
        const auto deadline = GetTickCount64() + 3000;
        do {
            uint32_t count = 0;
            const Source* list = sources_(finder_, &count);
            for (uint32_t i = 0; list && i < count; ++i) {
                if (list[i].name && name == list[i].name) {
                    const Settings settings{list[i], 0, 100, false, "LanStream Receiver"};
                    receiver_ = createReceiver_(&settings);
                    return receiver_ != nullptr;
                }
            }
            wait_(finder_, 100);
        } while (GetTickCount64() < deadline);
        return false;
    }

    bool capture(Frame& frame) { return capture_(receiver_, &frame, nullptr, nullptr, 100) == 1; }
    void release(const Frame& frame) { free_(receiver_, &frame); }

private:
    template<class T> T function(const char* name) { return reinterpret_cast<T>(GetProcAddress(dll_, name)); }
    HMODULE dll_ = nullptr;
    std::string error_;
    void* finder_ = nullptr;
    void* receiver_ = nullptr;
    void (*destroy_)() = nullptr;
    void (*closeFinder_)(void*) = nullptr;
    bool (*wait_)(void*,uint32_t) = nullptr;
    const Source* (*sources_)(void*,uint32_t*) = nullptr;
    void* (*createReceiver_)(const Settings*) = nullptr;
    void (*closeReceiver_)(void*) = nullptr;
    int (*capture_)(void*,Frame*,void*,void*,uint32_t) = nullptr;
    void (*free_)(void*,const Frame*) = nullptr;
};

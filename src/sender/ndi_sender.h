#pragma once

#include <windows.h>
#include <cstdint>
#include <limits>
#include <string>
#include "../common/ndi_runtime.h"

// C ABI of the NDI SDK sender functions loaded from the installed runtime.
class NdiSender {
    struct Settings {
        const char* name;
        const char* groups;
        bool clockVideo;
        bool clockAudio;
    };
    struct VideoFrame {
        int width, height, fourcc, rateNumerator, rateDenominator;
        float aspect;
        int format;
        int64_t timecode;
        const uint8_t* data;
        int stride;
        const char* metadata;
        int64_t timestamp;
    };
    HMODULE library_ = nullptr;
    void* sender_ = nullptr;
    void (*destroy_)() = nullptr;
    void (*close_)(void*) = nullptr;
    void (*send_)(void*, const VideoFrame*) = nullptr;
    int (*connections_)(void*, uint32_t) = nullptr;
    std::string loadError_;

public:
    NdiSender() = default;
    NdiSender(const NdiSender&) = delete;
    NdiSender& operator=(const NdiSender&) = delete;

    ~NdiSender() {
        if (sender_) close_(sender_);
        if (destroy_) destroy_();
        if (library_) FreeLibrary(library_);
    }

    const char* open(const char* name) {
        DWORD error = ERROR_SUCCESS;
        library_ = ndi_runtime::load(error);
        if (!library_) {
            loadError_ = ndi_runtime::failure(error);
            return loadError_.c_str();
        }
        const auto initialize = reinterpret_cast<bool (*)()>(GetProcAddress(library_, "NDIlib_initialize"));
        const auto destroy = reinterpret_cast<void (*)()>(GetProcAddress(library_, "NDIlib_destroy"));
        const auto create = reinterpret_cast<void* (*)(const Settings*)>(GetProcAddress(library_, "NDIlib_send_create"));
        close_ = reinterpret_cast<void (*)(void*)>(GetProcAddress(library_, "NDIlib_send_destroy"));
        send_ = reinterpret_cast<void (*)(void*, const VideoFrame*)>(GetProcAddress(library_, "NDIlib_send_send_video_v2"));
        connections_ = reinterpret_cast<int (*)(void*, uint32_t)>(GetProcAddress(library_, "NDIlib_send_get_no_connections"));
        if (!initialize || !destroy || !create || !close_ || !send_ || !connections_)
            return "NDI Runtime 缺少发送接口。下一步：重新安装官方 NDI 6 x64 Runtime。";
        if (!initialize()) return "NDI Runtime 初始化失败。下一步：检查 Runtime 安装和处理器兼容性。";
        destroy_ = destroy;
        const Settings settings{name, nullptr, false, false};
        sender_ = create(&settings);
        return sender_ ? nullptr : "无法创建 NDI 画面源。请检查 Runtime 和系统资源。";
    }

    void send(const uint8_t* data, int width, int height, int pitch, int fps, int64_t tc, bool packed) const {
        constexpr int bgrx = 'B' | ('G' << 8) | ('R' << 16) | ('X' << 24);
        constexpr int uyvy = 'U' | ('Y' << 8) | ('V' << 16) | ('Y' << 24);
        const VideoFrame frame{width, height, packed ? uyvy : bgrx, fps, 1, static_cast<float>(width) / height,
                               1, tc, data, pitch, nullptr, 0};
        send_(sender_, &frame);
    }

    int connections() const { return connections_(sender_, 0); }
};

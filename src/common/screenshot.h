#pragma once

#include "ini_reader.h"
#include "errors.h"
#include <wincodec.h>
#include <wrl/client.h>
#include <condition_variable>
#include <filesystem>
#include <mutex>
#include <thread>
#include <vector>

namespace screenshot {
namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

struct Settings {
    fs::path directory;
    unsigned intervalMs = 0;
    bool inputOnly = false;
};

template<class Ini>
unsigned readIntervalMs(const Ini& ini) {
    auto raw = ini.get("Screenshot", "interval_ms", "");
    const bool legacy = raw.empty();
    if (legacy) raw = ini.get("Screenshot", "interval_seconds", "1");
    char* end = nullptr;
    const long value = std::strtol(raw.c_str(), &end, 10);
    if (end == raw.c_str() || *end || value < 1 || value > (legacy ? 86400 : 86400000)) return 0;
    return static_cast<unsigned>(value) * (legacy ? 1000u : 1u);
}

inline fs::path directoryPath(const std::wstring& path, const std::string& value) {
    auto folder = fs::u8path(value);
    if (folder.empty()) folder = L"截图";
    if (folder.is_relative()) folder = fs::path(path).parent_path() / folder;
    return folder.lexically_normal();
}

inline Settings settings(const std::wstring& path, const char* role) {
    IniReader ini(es::err::wideToUtf8(path));
    const bool desktop = std::strcmp(role, "desktop") == 0;
    if (!desktop && ini.get("Screenshot", role, "0") != "1") return {};
    const unsigned interval = readIntervalMs(ini);
    if (!interval) {
        es::err::log("[错误] 截图间隔无效。下一步：在截图页填写 1 至 86400000 毫秒后重新启动。");
        return {};
    }
    try {
        return {directoryPath(path, ini.get("Screenshot", "directory", "")), interval,
                ini.get("Screenshot", "input_only", "0") == "1"};
    } catch (const fs::filesystem_error&) {
        es::err::log("[错误] 截图目录无法读取为 UTF-8 路径。下一步：在截图页重新填写并保存目录。");
        return {};
    }
}

inline HRESULT save(IWICImagingFactory* factory, const fs::path& dir, const wchar_t* role,
                    BYTE* pixels, UINT width, UINT height, UINT stride) {
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) {
        std::error_code statusError;
        if (fs::is_regular_file(dir, statusError)) return HRESULT_FROM_WIN32(ERROR_DIRECTORY);
        return HRESULT_FROM_WIN32(ec.value());
    }
    SYSTEMTIME time{};
    GetLocalTime(&time);
    wchar_t name[128]{};
    swprintf_s(name, L"%s-%04u%02u%02u-%02u%02u%02u-%03u-%lu-%llu.png", role,
        time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond,
        time.wMilliseconds, GetCurrentProcessId(), static_cast<unsigned long long>(GetTickCount64()));
    const auto target = dir / name;
    auto temp = dir / (std::wstring(role) + L"-" + std::to_wstring(GetCurrentProcessId()) + L".tmp");
    ComPtr<IWICBitmap> bitmap;
    ComPtr<IWICFormatConverter> converter;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    HRESULT hr = factory->CreateBitmapFromMemory(width, height, GUID_WICPixelFormat32bppBGR, stride,
                                                 stride * height, pixels, &bitmap);
    if (SUCCEEDED(hr)) hr = factory->CreateFormatConverter(&converter);
    if (SUCCEEDED(hr)) hr = converter->Initialize(bitmap.Get(), GUID_WICPixelFormat24bppBGR,
        WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom);
    if (SUCCEEDED(hr)) hr = factory->CreateStream(&stream);
    if (SUCCEEDED(hr)) hr = stream->InitializeFromFilename(temp.c_str(), GENERIC_WRITE);
    if (SUCCEEDED(hr)) hr = factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
    if (SUCCEEDED(hr)) hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
    if (SUCCEEDED(hr)) hr = encoder->CreateNewFrame(&frame, nullptr);
    if (SUCCEEDED(hr)) hr = frame->Initialize(nullptr);
    if (SUCCEEDED(hr)) hr = frame->SetSize(width, height);
    WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
    if (SUCCEEDED(hr)) hr = frame->SetPixelFormat(&format);
    if (SUCCEEDED(hr) && format != GUID_WICPixelFormat24bppBGR) hr = WINCODEC_ERR_UNSUPPORTEDPIXELFORMAT;
    if (SUCCEEDED(hr)) hr = frame->WriteSource(converter.Get(), nullptr);
    if (SUCCEEDED(hr)) hr = frame->Commit();
    if (SUCCEEDED(hr)) hr = encoder->Commit();
    frame.Reset();
    encoder.Reset();
    stream.Reset();
    if (SUCCEEDED(hr) && !MoveFileExW(temp.c_str(), target.c_str(), 0))
        hr = HRESULT_FROM_WIN32(GetLastError());
    if (FAILED(hr)) DeleteFileW(temp.c_str());
    return hr;
}

inline void logFailure(HRESULT hr, const fs::path& dir) {
    if (hr == HRESULT_FROM_WIN32(ERROR_DIRECTORY)) {
        es::err::log("[错误] 截图保存路径指向文件：%s。下一步：在截图页填写文件夹路径。",
                     es::err::wideToUtf8(dir.wstring()).c_str());
        return;
    }
    es::err::log("[错误] PNG 截图保存失败：HRESULT=0x%08X，目录=%s。下一步：检查目录权限与磁盘剩余空间；"
                 "编码错误时请检查 Windows 图像组件。",
                 static_cast<unsigned>(hr), es::err::wideToUtf8(dir.wstring()).c_str());
}

class Writer {
public:
    ~Writer() {
        if (!worker_.joinable()) return;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stop_ = true;
        }
        ready_.notify_one();
        worker_.join();
    }

    void start(Settings cfg, const wchar_t* role) {
        if (!cfg.intervalMs) return;
        cfg_ = std::move(cfg);
        role_ = role;
        try {
            worker_ = std::thread([this] { run(); });
        } catch (const std::system_error&) {
            cfg_.intervalMs = 0;
            es::err::log("[错误] 无法启动截图写盘线程。下一步：关闭其他占用资源的程序后重试。");
        }
    }

    void sample(const BYTE* pixels, int width, int height, int stride) {
        if (!cfg_.intervalMs) return;
        const auto now = GetTickCount64();
        if (now < next_) return;
        next_ = now + cfg_.intervalMs;
        std::unique_lock<std::mutex> lock(mutex_, std::try_to_lock);
        if (!lock || pending_ || writing_ || failed_) return;
        try {
            data_.assign(pixels, pixels + static_cast<size_t>(stride) * height);
        } catch (const std::bad_alloc&) {
            failed_ = true;
            es::err::log("[错误] 截图缓冲区分配失败。下一步：关闭占用内存的程序或缩小传输尺寸。");
            return;
        }
        width_ = static_cast<UINT>(width);
        height_ = static_cast<UINT>(height);
        stride_ = static_cast<UINT>(stride);
        pending_ = true;
        ready_.notify_one();
    }

private:
    void run() {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ComPtr<IWICImagingFactory> factory;
        HRESULT hr = com;
        if (SUCCEEDED(hr)) hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                                  IID_PPV_ARGS(&factory));
        if (FAILED(hr)) {
            logFailure(hr, cfg_.directory);
            std::lock_guard<std::mutex> lock(mutex_);
            failed_ = true;
        } else {
            std::unique_lock<std::mutex> lock(mutex_);
            while (true) {
                ready_.wait(lock, [this] { return pending_ || stop_; });
                if (stop_ && !pending_) break;
                pending_ = false;
                writing_ = true;
                lock.unlock();
                hr = save(factory.Get(), cfg_.directory, role_, data_.data(), width_, height_, stride_);
                if (FAILED(hr)) logFailure(hr, cfg_.directory);
                lock.lock();
                writing_ = false;
                if (FAILED(hr)) { failed_ = true; break; }
            }
        }
        factory.Reset();
        if (SUCCEEDED(com)) CoUninitialize();
    }

    Settings cfg_;
    const wchar_t* role_ = nullptr;
    std::mutex mutex_;
    std::condition_variable ready_;
    std::thread worker_;
    std::vector<BYTE> data_;
    ULONGLONG next_ = 0;
    UINT width_ = 0, height_ = 0, stride_ = 0;
    bool stop_ = false, pending_ = false, writing_ = false, failed_ = false;
};
}

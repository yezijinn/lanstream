#pragma once

#include "../common/screenshot.h"
#include <dxgi1_6.h>
#include <algorithm>

namespace screenshot {
inline bool primarySdr() {
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;
    const auto primary = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(i, &adapter) != S_OK) break;
        for (UINT j = 0;; ++j) {
            ComPtr<IDXGIOutput> output;
            if (adapter->EnumOutputs(j, &output) != S_OK) break;
            DXGI_OUTPUT_DESC base{};
            if (FAILED(output->GetDesc(&base)) || base.Monitor != primary) continue;
            ComPtr<IDXGIOutput6> info;
            DXGI_OUTPUT_DESC1 desc{};
            return SUCCEEDED(output.As(&info)) && SUCCEEDED(info->GetDesc1(&desc)) &&
                   desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
        }
    }
    return false;
}

inline HRESULT saveDesktop(IWICImagingFactory* factory, const Settings& cfg, ULONGLONG& capturedAt) {
    const int width = GetSystemMetrics(SM_CXSCREEN);
    const int height = GetSystemMetrics(SM_CYSCREEN);
    if (width <= 0 || height <= 0) {
        es::err::log("[错误] 无法取得主显示器尺寸。下一步：确认主显示器在线后重试。");
        return E_FAIL;
    }
    const auto screen = GetDC(nullptr);
    if (!screen) {
        es::err::log("[错误] 无法访问当前 Windows 桌面。下一步：解锁桌面后重试。");
        return E_ACCESSDENIED;
    }
    const auto memory = CreateCompatibleDC(screen);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    const auto bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    const auto old = memory && bitmap ? SelectObject(memory, bitmap) : nullptr;
    HRESULT hr = E_FAIL;
    if (old && old != HGDI_ERROR && bits &&
        BitBlt(memory, 0, 0, width, height, screen, 0, 0, SRCCOPY | CAPTUREBLT)) {
        GdiFlush();
        capturedAt = GetTickCount64();
        hr = save(factory, cfg.directory, L"全屏", static_cast<BYTE*>(bits),
                  static_cast<UINT>(width), static_cast<UINT>(height), static_cast<UINT>(width) * 4);
        if (FAILED(hr)) logFailure(hr, cfg.directory);
    } else {
        es::err::log("[错误] 无法从 Windows 桌面读取主显示器画面。下一步：解锁桌面，确认显示器在线后重新开始。");
    }
    if (old && old != HGDI_ERROR) SelectObject(memory, old);
    if (bitmap) DeleteObject(bitmap);
    if (memory) DeleteDC(memory);
    ReleaseDC(nullptr, screen);
    return hr;
}

inline int runDesktop(const std::wstring& path) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const Settings cfg = settings(path, "desktop");
    if (!cfg.intervalMs) return 2;
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(com)) { logFailure(com, cfg.directory); return 2; }
    struct ComCleanup { ~ComCleanup() { CoUninitialize(); } } cleanup;
    ComPtr<IWICImagingFactory> factory;
    const HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                        IID_PPV_ARGS(&factory));
    if (FAILED(hr)) { logFailure(hr, cfg.directory); return 2; }
    LASTINPUTINFO input{sizeof(LASTINPUTINFO), 0};
    if (cfg.inputOnly && !GetLastInputInfo(&input)) {
        es::err::log("[错误] 无法读取 Windows 输入活动时间。下一步：关闭输入条件，或重新登录当前桌面后重试。");
        return 2;
    }
    DWORD lastInput = input.dwTime;
    const auto interval = static_cast<ULONGLONG>(cfg.intervalMs);
    auto next = GetTickCount64() + interval;
    while (true) {
        const auto now = GetTickCount64();
        if (now >= next && (!cfg.inputOnly || (GetLastInputInfo(&input) && input.dwTime != lastInput))) {
            if (!primarySdr()) {
                es::err::log("[错误] 无法确认主显示器为标准 SDR。下一步：关闭 Windows HDR 或选用标准 SDR 主显示器后重试。");
                return 3;
            }
            ULONGLONG capturedAt = 0;
            if (FAILED(saveDesktop(factory.Get(), cfg, capturedAt))) return 4;
            lastInput = input.dwTime;
            next = capturedAt + interval;
        }
        const auto after = GetTickCount64();
        Sleep(after < next ? static_cast<DWORD>((std::min)(next - after, 100ull)) : cfg.inputOnly ? 20u : 1u);
    }
}
}

#include "target_motion.h"
#include "target_scene.h"
#include <timeapi.h>

#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace automation {
namespace {
using Microsoft::WRL::ComPtr;

constexpr wchar_t kClassName[] = L"LanStreamTargetScene";


std::string narrow(const std::wstring& text) {
    if (text.empty()) return {};
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, text.c_str(),
                                          static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                        out.data(), bytes, nullptr, nullptr);
    return out;
}

bool decodeImage(const std::wstring& path, int& width, int& height, HDC& memory, HBITMAP& bitmap,
                 void*& pixels, std::string* error) {
    ComPtr<IWICImagingFactory> factory;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&factory));
    if (FAILED(hr)) {
        if (error) *error = "WIC factory unavailable";
        return false;
    }
    ComPtr<IWICBitmapDecoder> decoder;
    hr = factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                            WICDecodeMetadataCacheOnLoad, &decoder);
    if (FAILED(hr)) {
        if (error) *error = "cannot open image: " + narrow(path);
        return false;
    }
    ComPtr<IWICBitmapFrameDecode> frame;
    hr = decoder->GetFrame(0, &frame);
    if (SUCCEEDED(hr)) hr = frame->GetSize(reinterpret_cast<UINT*>(&width), reinterpret_cast<UINT*>(&height));
    ComPtr<IWICFormatConverter> converter;
    if (SUCCEEDED(hr)) hr = factory->CreateFormatConverter(&converter);
    if (SUCCEEDED(hr)) hr = converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGR,
                                                  WICBitmapDitherTypeNone, nullptr, 0,
                                                  WICBitmapPaletteTypeCustom);
    if (FAILED(hr) || width <= 0 || height <= 0) {
        if (error) *error = "unsupported image format";
        return false;
    }

    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    HDC screen = GetDC(nullptr);
    memory = CreateCompatibleDC(screen);
    ReleaseDC(nullptr, screen);
    if (!memory) {
        if (error) *error = "CreateCompatibleDC failed";
        return false;
    }
    bitmap = CreateDIBSection(memory, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
    if (!bitmap || !pixels) {
        if (error) *error = "CreateDIBSection failed";
        return false;
    }
    SelectObject(memory, bitmap);
    const UINT stride = static_cast<UINT>(width) * 4;
    hr = converter->CopyPixels(nullptr, stride, stride * static_cast<UINT>(height),
                               static_cast<BYTE*>(pixels));
    if (FAILED(hr)) {
        if (error) *error = "image conversion failed";
        return false;
    }
    return true;
}

} // namespace

std::vector<unsigned char> benchmarkCrop(const std::wstring& path,int side){
    int w=0,h=0;HDC dc=nullptr;HBITMAP bitmap=nullptr;void* pixels=nullptr;
    std::string error;
    auto hr=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    struct Cleanup{
        HDC& dc;HBITMAP& image;HRESULT hr;
        ~Cleanup(){if(dc)DeleteDC(dc);if(image)DeleteObject(image);if(SUCCEEDED(hr))CoUninitialize();}
    } cleanup{dc,bitmap,hr};
    if(!decodeImage(path,w,h,dc,bitmap,pixels,&error))throw std::runtime_error(error);
    if(side>w || side>h)throw std::runtime_error("test image smaller than input");
    std::vector<unsigned char> out(static_cast<size_t>(side)*side*4);
    for(int y=0;y<side;y++){
        auto offset=(static_cast<size_t>((h-side)/2+y)*w+(w-side)/2)*4;
        std::memcpy(out.data()+static_cast<size_t>(y)*side*4,static_cast<unsigned char*>(pixels)+offset,side*4);
    }
    return out;
}

TargetScene::~TargetScene() { close(); }

LRESULT CALLBACK TargetScene::windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* scene = reinterpret_cast<TargetScene*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
        scene = static_cast<TargetScene*>(create->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(scene));
    }
    switch (message) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT:
        if (scene) {
            PAINTSTRUCT paint{};
            HDC dc = BeginPaint(hwnd, &paint);
            if (scene->memory_ && scene->bitmap_) {
                // Redraw the centered source on first paint, exposure or relocation only.
                if (paint.rcPaint.right > 1 || paint.rcPaint.bottom > 1) {
                    RECT client{};
                    GetClientRect(hwnd, &client);
                    // Keep the old frame visible until the next image is copied. Clearing
                    // the crop before BitBlt allowed DXGI to sample a transient black frame.
                    const int x=(client.right-scene->width_)/2+scene->paintOffset_.x;
                    const int h=scene->height_-scene->paintCut_;
                    const int y=(client.bottom-h)/2+scene->paintOffset_.y;
                    if(scene->paintCut_){
                        StretchBlt(dc,x,y,scene->width_,h,scene->memory_,0,0,scene->width_,scene->height_,SRCCOPY);
                    } else
                    BitBlt(dc,x,y,scene->width_,scene->height_,scene->memory_,0,0,SRCCOPY);
                    if(scene->paintWall_){
                        const int mid=(scene->fixedViewport_?client.right/2+scene->paintMotionX_:x+scene->width_/2), wall=scene->paintWall_;
                        RECT cover=wall>0 ? RECT{mid+32-wall,0,client.right,client.bottom}
                                          : RECT{0,0,mid-32-wall,client.bottom};
                        FillRect(dc,&cover,static_cast<HBRUSH>(GetStockObject(DKGRAY_BRUSH)));
                    }
                    if(x>0 || y>0 || x+scene->width_<client.right || y+h<client.bottom){
                        const int saved=SaveDC(dc);
                        if(saved){
                            ExcludeClipRect(dc,x,y,x+scene->width_,y+h);
                            FillRect(dc,&client,static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
                            RestoreDC(dc,saved);
                        }
                    }
                }
                // Keep DXGI active without changing any pixels of the model crop.
                // TickCount can repeat on consecutive paints. Every repaint
                // must change the marker even if the desktop clock is coarse.
                const auto marker=++scene->pulse_;
                SetPixelV(dc,0,0,RGB(marker & 255, (marker >> 8) & 255,0));
                auto now=std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count();
                if (scene->paints_.fetch_add(1)>0) {
                    const auto gap=now-scene->lastPaintUs_;
                    if(gap>scene->maxPaintGapUs_.load())scene->maxPaintGapUs_=gap;
                }
                scene->lastPaintUs_=now;
            }
            EndPaint(hwnd, &paint);
        }
        return 0;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        if (scene) {
            scene->hwnd_ = nullptr;
            scene->closing_ = true;
            scene->visible_ = false;
        }
        return 0;
    default: break;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

bool TargetScene::open(const std::wstring& imagePath, std::string* error) {
    close();
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool ownsCom = SUCCEEDED(com);
    if (!decodeImage(imagePath, width_, height_, memory_, bitmap_, pixels_, error)) {
        if (ownsCom) CoUninitialize();
        return false;
    }
    if (ownsCom) CoUninitialize();

    RECT work{};
    work.right=GetSystemMetrics(SM_CXSCREEN); work.bottom=GetSystemMetrics(SM_CYSCREEN);
    base_.x = (work.left + work.right) / 2;
    base_.y = (work.top + work.bottom) / 2;
    anchor_.x = (work.left + work.right) / 2;
    anchor_.y = (work.top + work.bottom) / 2;
    world_ = base_;
    screen_ = base_;
    started_ = GetTickCount64();
    phase_ = 0;

    closing_ = false;
    std::promise<bool> ready;
    std::future<bool> future = ready.get_future();
    thread_ = std::thread([this, ready = std::move(ready)]() mutable { run(ready); });
    if (!future.get()) {
        close();
        if (error && error->empty()) *error = "cannot create target window";
        return false;
    }
    return visible_;
}

void TargetScene::close() {
    closing_ = true;
    if (thread_.joinable()) thread_.join();
    hwnd_ = nullptr;
    if (memory_) {
        DeleteDC(memory_);
        memory_ = nullptr;
    }
    if (bitmap_) {
        DeleteObject(bitmap_);
        bitmap_ = nullptr;
    }
    pixels_ = nullptr;
    visible_ = false;
}

void TargetScene::setMotion(const std::string& pattern, double amplitude, double speed) {
    std::lock_guard<std::mutex> lock(mutex_);
    motionStart_=std::chrono::steady_clock::now();
    sampleMs_=-1; stage_=-1;
    pattern_ = pattern;
    amplitude_ = std::clamp(amplitude, 0.0, 400.0);
    speed_ = std::clamp(speed, 0.05, 4.0);
    started_ = GetTickCount64();
    phase_ = 0;
}

void TargetScene::resetCamera() {
    POINT cursor{};
    GetCursorPos(&cursor);
    RECT work{};
    work.right=GetSystemMetrics(SM_CXSCREEN); work.bottom=GetSystemMetrics(SM_CYSCREEN);
    const int cx = (work.left + work.right) / 2;
    const int cy = (work.top + work.bottom) / 2;
    SetCursorPos(cx, cy);
    std::lock_guard<std::mutex> guard(mutex_);
    anchor_.x = cx;
    anchor_.y = cy;
    if(feedback_) anchor_=feedback_();
    world_ = base_;
    screen_ = base_;
    started_ = GetTickCount64();
}

POINT TargetScene::worldCenter() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return world_;
}

POINT TargetScene::screenCenter() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return screen_;
}

RECT TargetScene::windowRect() const {
    RECT rect{};
    if (HWND window = hwnd_) GetWindowRect(window, &rect);
    return rect;
}

void TargetScene::run(std::promise<bool>& ready) {
    HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool ownsCom = SUCCEEDED(com);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &TargetScene::windowProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
    wc.hbrBackground = reinterpret_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE,
                                kClassName, L"LanStream 目标场景", WS_POPUP | WS_VISIBLE,
                                base_.x - windowSize_ / 2, base_.y - windowSize_ / 2,
                                windowSize_, windowSize_, nullptr, nullptr,
                                GetModuleHandleW(nullptr), this);
    if (!hwnd) {
        ready.set_value(false);
        if (ownsCom) CoUninitialize();
        return;
    }
    // Some shells add WS_EX_LAYERED to topmost tool windows; clear it so the
    // bitmap is actually composited instead of staying fully transparent.
    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, style & ~WS_EX_LAYERED);
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
    if (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_LAYERED)
        SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA);

    hwnd_ = hwnd;
    visible_ = true;
    ShowWindow(hwnd, SW_SHOWNA);
    UpdateWindow(hwnd);
    ready.set_value(true);

    timeBeginPeriod(1);
    POINT lastCenter = base_;
    while (!closing_) {
        MSG msg{};
        bool quit = false;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) { quit = true; break; }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (quit || closing_) break;

        double t; ULONGLONG epoch;
        double offset = 0;
        std::string pattern;
        double amplitude = 0;
        double speed = 1;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            epoch=started_;
            t = static_cast<double>(GetTickCount64() - started_) / 1000.0;
            pattern = pattern_;
            if(pattern=="trackStop" || pattern=="mixed" || pattern=="mixedMirror")t=std::chrono::duration<double>(
                std::chrono::steady_clock::now()-motionStart_).count();
            amplitude = amplitude_;
            speed = speed_;
        }
        const auto pose=targetPose(pattern,t,amplitude,speed);
        offset=pose.x;
        POINT cursor{};
        GetCursorPos(&cursor);
        std::unique_lock<std::mutex> guard(mutex_);
        if(epoch!=started_ || pattern!=pattern_)continue;
        sampleMs_=static_cast<int>(std::lround(t*1000));
        if(feedback_) cursor=feedback_();
        const int dx = static_cast<int>((cursor.x - anchor_.x) * panGain_);
        const int dy = static_cast<int>((cursor.y - anchor_.y) * panGain_);
        const int sway=static_cast<int>(std::lround(pose.y));
        const int cut=static_cast<int>(std::lround(height_*.20*pose.squat)) & ~1;
        const int wall=wallPixels(pose.cover,pattern=="mixedMirror");
        const bool changed=cut!=paintCut_ || wall!=paintWall_;
        paintCut_=cut; paintWall_=wall;
        stage_=pose.stage;
        {
            world_.x = base_.x + static_cast<int>(offset);
            world_.y = base_.y + sway;
            screen_.x = world_.x - dx;
            screen_.y = world_.y - dy;
        }
        const auto shift=alignment_;
        guard.unlock();
        if (HWND window = hwnd_) {
            POINT center = screenCenter();
            const auto motionX=center.x-base_.x;
            if(fixedViewport_){
                center.x+=shift.x;
                center.y+=MulDiv(shift.y,height_-cut,height_);
            }
            const bool moved = center.x != lastCenter.x || center.y != lastCenter.y;
            if (moved && fixedViewport_) {
                // A moving window exposes the desktop once displacement exceeds
                // the 20 px border. Translate the bitmap instead, without scaling.
                paintMotionX_=motionX;
                paintOffset_={center.x-base_.x,center.y-base_.y};
                lastCenter=center;
            } else if (moved) {
                if (SetWindowPos(window, HWND_TOPMOST, center.x - windowSize_ / 2,
                                 center.y - windowSize_ / 2, 0, 0,
                                 SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER))
                    lastCenter = center;
            }
            // Keep the DXGI heartbeat in the 20 px margin outside the crop.
            constexpr RECT pulse{0,0,1,1};
            InvalidateRect(window, (moved || changed) ? nullptr : &pulse, FALSE);
            if (!moved || fixedViewport_) UpdateWindow(window);
        }
        Sleep(2);
    }
    timeEndPeriod(1);
    if (HWND window = hwnd_) {
        hwnd_ = nullptr;
        DestroyWindow(window);
    }
    visible_ = false;
    if (ownsCom) CoUninitialize();
}

} // namespace automation

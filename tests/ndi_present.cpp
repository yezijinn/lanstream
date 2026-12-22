#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <cstdint>
#include <cstdio>
#include <d3d11.h>
#include "../src/common/shared_surface.h"
#include <dxgi1_5.h>
#include <memory>
#include <vector>
#include <windows.h>
#include <wrl/client.h>
#include <psapi.h>
using Microsoft::WRL::ComPtr;
#define CHECK(expr)                                                                                                    \
    do                                                                                                                 \
    {                                                                                                                  \
        const HRESULT hr = (expr);                                                                                     \
        if (FAILED(hr))                                                                                                \
        {                                                                                                              \
            std::fprintf(stderr, "line %d error %08x\n", __LINE__, unsigned(hr));                                      \
            return 2;                                                                                                  \
        }                                                                                                              \
    } while (false)
static long long qpc()
{
    LARGE_INTEGER v;
    QueryPerformanceCounter(&v);
    return v.QuadPart;
}
#include "gpu_interval.h"
// Run in an empty test directory. Write only timing data. Each row
// means Present returned, not that the compositor displayed the frame.
int wmain(int argc, wchar_t **argv)
{
    if (argc < 3 || argc > 6 || (argc >= 4 && wcscmp(argv[3], L"1") && wcscmp(argv[3], L"2")) ||
        (argc >= 5 && wcscmp(argv[4], L"2") && wcscmp(argv[4], L"3")))
    {
        std::fprintf(stderr, "usage: ndi_present.exe frames.bgra present.csv [depth 1|2] [buffers 2|3] [timing.csv]\n");
        return 1;
    }
    SetProcessDPIAware();
    const int side = 320;
    const auto micros = [](long long ticks, long long frequency) {
        return ticks / frequency * 1000000 + (ticks % frequency) * 1000000 / frequency;
    };
    // Only this synthetic producer chooses the presentation mode. The sender
    // receives no handle to this swap chain and never changes another process.
    wchar_t mode[16]{};
    if (GetEnvironmentVariableW(L"LANSTREAM_TEST_MODE", mode, 16) >= 16) return 1;
    const bool cover = !wcscmp(mode, L"cover") || !wcscmp(mode, L"cover0");
    bool immediate = !wcscmp(mode, L"small0") || !wcscmp(mode, L"cover0");
    if (*mode && !cover && !immediate && wcscmp(mode, L"small")) return 1;
    // Activation is explicit and restricted to a dedicated test window. Never
    // retry on focus loss or change the foreground policy of another program.
    wchar_t request[3]{};
    const DWORD requestSize = GetEnvironmentVariableW(L"LANSTREAM_TEST_FOREGROUND", request, 3);
    if (requestSize && (requestSize != 1 || request[0] != L'1' || !cover || argc != 6)) return 1;
    const bool activate = requestSize == 1;
    const bool series = activate && GetEnvironmentVariableW(L"LANSTREAM_TEST_SERIES", nullptr, 0);
    // Explicit unattended test launch only. Leave an active desktop alone.
    wchar_t autoMode[2]{};
    const DWORD autoLength = GetEnvironmentVariableW(L"LANSTREAM_TEST_UNATTENDED", autoMode, 2);
    const bool unattended = autoLength == 1 && autoMode[0] == L'1';
    if (autoLength && (!unattended || !series)) return 7;
    LASTINPUTINFO idle{sizeof(LASTINPUTINFO), 0};
    if (unattended && (!GetLastInputInfo(&idle) || GetTickCount()-idle.dwTime < 20000))
        return 7;
    const int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    if (sw < side || sh < side) return 1;
    const int width = cover ? sw : side, height = cover ? sh : side;
    const UINT left = UINT((width - side) / 2), top = UINT((height - side) / 2);
    const D3D11_BOX crop{left, top, 0, left + side, top + side, 1};
    HANDLE file =
        CreateFileW(argv[1], GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);

    if (file == INVALID_HANDLE_VALUE)
        return 1;
    LARGE_INTEGER length{}, freq{};
    QueryPerformanceFrequency(&freq);
    if (!GetFileSizeEx(file, &length) || length.QuadPart <= 0 || length.QuadPart % (side * side * 4) != 0)
        return 1;
    HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    auto bytes = static_cast<const unsigned char *>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0));
    if (!bytes)
        return 1;
    // A mapped file is not resident just because MapViewOfFile succeeded.
    // Prepare only this synthetic fixture, before the foreground interval.
    // Never lock pages, flush system caches, or change a game process.
    wchar_t memoryMode[12]{};
    const auto nmode = GetEnvironmentVariableW(L"LANSTREAM_TEST_INPUT_PAGES", memoryMode, 12);
    if (nmode >= 12 || (nmode && (!series || (wcscmp(memoryMode,L"warm") &&
        wcscmp(memoryMode,L"cold"))))) return 1;
    const bool warm = nmode ? !wcscmp(memoryMode,L"warm") : unattended;
    const bool checkPages = nmode != 0;
    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    constexpr size_t imageBytes = side * side * 4;
    if (checkPages && system.dwPageSize != 4096) return 1;
    if (warm) {
        MEMORYSTATUSEX memory{};
        memory.dwLength = sizeof(memory);
        const auto size = static_cast<SIZE_T>(length.QuadPart);
        if (!GlobalMemoryStatusEx(&memory) || size > 1024ull * 1024 * 1024 ||
            size > memory.ullAvailPhys / 4) {
            std::fprintf(stderr, "test input too large to prepare without memory pressure\n");
            return 7;
        }
        const auto began = qpc();
        // The hint alone does not populate the process working set.
        WIN32_MEMORY_RANGE_ENTRY region{const_cast<unsigned char*>(bytes), size};
        const BOOL hinted = PrefetchVirtualMemory(GetCurrentProcess(), 1, &region, 0);
        const volatile unsigned char* pages = bytes;
        for (SIZE_T pos = 0; pos < size; pos += system.dwPageSize) {
            if ((pos & 0xffffff) == 0 && (GetAsyncKeyState(VK_F1) & 0x8000)) return 7;
            static_cast<void>(pages[pos]);
        }
        std::fprintf(stderr,"input warmup bytes=%zu hinted=%d us=%lld\n", size, hinted,
                     micros(qpc()-began,freq.QuadPart));
    }
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    wc.lpszClassName = L"LanStreamNdiPresent";
    if (!RegisterClassW(&wc)) return 2;
    // The same source must be eligible for explicit WGC window capture.
    // Tool windows can be rejected by CreateForWindow on Windows.
    HWND window =
        CreateWindowExW(WS_EX_APPWINDOW | (activate ? 0u : WS_EX_NOACTIVATE | WS_EX_TOPMOST),
                        wc.lpszClassName, L"NDI - F1", WS_POPUP,
                        (sw - width) / 2, (sh - height) / 2, width, height, nullptr, nullptr, wc.hInstance, nullptr);
    if (!window)
        return 2;
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    CHECK(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                            D3D11_SDK_VERSION, &dev, nullptr, &ctx));
    ComPtr<IDXGIDevice> dx;
    CHECK(dev.As(&dx));
    ComPtr<IDXGIAdapter> ad;
    CHECK(dx->GetAdapter(&ad));
    ComPtr<IDXGIFactory2> factory;
    CHECK(ad->GetParent(IID_PPV_ARGS(&factory)));
    DXGI_SWAP_CHAIN_DESC1 d{};
    d.Width = UINT(width);
    d.Height = UINT(height);
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.BufferCount = argc >= 5 ? UINT(argv[4][0] - L'0') : 3u;
    d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    d.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    HANDLE pacer = nullptr;
    if (immediate || series) {
        ComPtr<IDXGIFactory5> f5;
        CHECK(factory.As(&f5));
        BOOL supported = FALSE;
        CHECK(f5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &supported, sizeof supported));
        if (!supported) return 3;
        d.Flags |= DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
        pacer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (!pacer) return 3;
    }
    ComPtr<IDXGISwapChain1> sc;
    CHECK(factory->CreateSwapChainForHwnd(dev.Get(), window, &d, nullptr, nullptr, &sc));
    ComPtr<IDXGISwapChain2> sc2;
    CHECK(sc.As(&sc2));
    const UINT initialDepth = argc >= 4 ? UINT(argv[3][0] - L'0') : 2u;
    UINT depth = initialDepth;
    CHECK(sc2->SetMaximumFrameLatency(depth));
    HANDLE ready = sc2->GetFrameLatencyWaitableObject();
    if (!ready)
        return 3;
    ComPtr<ID3D11Texture2D> back;
    CHECK(sc->GetBuffer(0, IID_PPV_ARGS(&back)));
    ether_stream::surface::Publisher publisher;
    const bool share = GetEnvironmentVariableW(L"LANSTREAM_TEST_PUBLISH", nullptr, 0)!=0;
    if (share && (cover || immediate)) return 3;
    if (share) CHECK(publisher.start(dev.Get(),window,side));
    ComPtr<ID3D11RenderTargetView> target;
    if (cover) CHECK(dev->CreateRenderTargetView(back.Get(), nullptr, &target));
    long long origin = 0, slot = 0;
    // Test source only. Optional phase reference is always measured on this
    // swap chain. The desktop sender cannot submit or time another app's frames.
    const bool phaseTest = series && GetEnvironmentVariableW(L"LANSTREAM_TEST_PHASE", nullptr, 0);
    // Optional counterfactual on our synthetic window only. Never change
    // another program's timing. Keep the same requested submission phase.
    wchar_t precision[2]{};
    const DWORD nprec = GetEnvironmentVariableW(L"LANSTREAM_TEST_PRECISE", precision, 2);
    wchar_t opt[2]{};
    const DWORD measure=GetEnvironmentVariableW(L"LANSTREAM_TEST_GPU_TIME",opt,2);
    GpuInterval gpu;
    if (measure && (measure!=1 || opt[0]!=L'1' || argc!=6 || share ||
                    !gpu.open(ad.Get(),dev.Get(),ctx.Get()))) return 8;
    if (nprec && (nprec != 1 || precision[0] != L'1' || !phaseTest)) return 1;
    const long long guard = nprec ? freq.QuadPart * 800 / 1000000 : 0;
    long long syncTick = 0, lastDue = 0;
    UINT leadUs = 0;
    std::fprintf(stderr,"test size=%dx%d interval=%u flags=%u\n",width,height,immediate ? 0u : 1u,d.Flags);
    // A non-interactive launcher may have no right to activate a window.
    // Use a small explicit opt-in before covering the screen. No fake input.
    const ULONGLONG expires = GetTickCount64() + 65000;
    if (unattended) {
        LASTINPUTINFO confirm{sizeof(LASTINPUTINFO), 0};
        if (!GetLastInputInfo(&confirm) || confirm.dwTime != idle.dwTime) return 7;
        POINT cursor{};
        if (!GetCursorPos(&cursor) ||
            (cursor.x >= int(left) && cursor.x < int(left) + side &&
             cursor.y >= int(top) && cursor.y < int(top) + side)) return 7;
        ShowWindow(window, SW_SHOW);
        if (GetForegroundWindow() != window) SetForegroundWindow(window);
        if (GetForegroundWindow() != window) return 7;
    } else if (series) {
        if (!SetWindowPos(window, HWND_TOPMOST, (sw - 500) / 2, (sh - 110) / 2,
                          500, 110, SWP_NOACTIVATE)) return 7;
        HWND label = CreateWindowExW(0, L"STATIC",
            L"LanStream  \x00b7  \u5355\u51fb\u6b64\u5904\u5f00\u59cb\u524d\u53f0\u6d4b\u8bd5    F1 \u53d6\u6d88",
            WS_CHILD | WS_VISIBLE | SS_CENTER | SS_CENTERIMAGE, 0, 0, 500, 110, window,
            nullptr, wc.hInstance, nullptr);
        if (!label) return 7;
        ShowWindow(window, SW_SHOWNOACTIVATE);
        UpdateWindow(window);
        std::fprintf(stderr,"waiting for activation\n");
        const auto limit = GetTickCount64() + 100000;
        while (GetForegroundWindow() != window) {
            MSG input{};
            while (PeekMessageW(&input, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&input);
                DispatchMessageW(&input);
            }
            if (!IsWindowVisible(window) || GetTickCount64() > limit ||
                (GetAsyncKeyState(VK_F1) & 0x8000) ||
                GetFileAttributesW(L"stop.flag") != INVALID_FILE_ATTRIBUTES) return 7;
            Sleep(16);
        }
        DestroyWindow(label);
        if (!SetWindowPos(window, HWND_NOTOPMOST, 0, 0, width, height, SWP_SHOWWINDOW)) return 7;
    } else ShowWindow(window, activate ? SW_SHOW : SW_SHOWNOACTIVATE);
    if (!series && activate && GetForegroundWindow() != window) SetForegroundWindow(window);
    const DWORD owner = GetCurrentThreadId();
    std::fprintf(stderr, "presenter tid=%lu requested=%d foreground=%d\n", owner,
                 int(activate), int(GetForegroundWindow() == window));
    UpdateWindow(window);
    if (series) {
        if (GetForegroundWindow() != window) return 7;
        auto signal = _wfopen(L"active.flag", L"wbx");
        if (!signal) return 7;
        fclose(signal);
    }
    MSG msg{};
    size_t index = 0;
    auto out = _wfopen(argv[2], L"wbx");
    if (!out)
        return 4;
    // Sidecar is opt-in. Leave the original four-column stream unchanged.
    auto timeline = argc == 6 ? _wfopen(argv[5], L"wbx") : nullptr;
    if (argc == 6 && !timeline) return 4;
    if (timeline) {
        setvbuf(timeline, nullptr, _IOFBF, 1024 * 1024);
        std::fprintf(timeline, "id,wait_begin,wait_end,upload_begin,present_begin,present_end,stats_end,depth,buffers,"
                               "timeouts,hr,displayed,present_refresh,sync_refresh,sync_us,owner,foreground,pace_begin,pace_due,pace_end,interval,lead_us,clear_end,probe_begin,probe_end,resident_pages,guard_us,spin_begin\n");
    }
    struct Observation {
        size_t source;
        UINT count, depth, timeouts;
        long long waiting, woke, start, submitted, end, queried;
        HRESULT result;
        DXGI_FRAME_STATISTICS stats;
        bool foreground, immediate;
        long long paceBegin, paceDue, paceEnd;
        UINT lead;
        long long cleared, probeBegin, probeEnd;
        int residentPages;
        long long spinBegin;
    };
    // Bounded, pre-touched trace. A full diagnostic log ends the test instead
    // of injecting a synchronous disk flush into the measured render loop.
    std::vector<Observation> trace(timeline ? (phaseTest ? 196608u : 131072u) : 0u);
    size_t used = 0;
    UINT timeouts = 0;
    bool lostFocus = false;
    const auto stamp = [&]() { return timeline ? micros(qpc(), freq.QuadPart) : 0LL; };
    setvbuf(out, nullptr, _IOFBF, 65536);
    std::fprintf(out, "start_us,end_us,index,present\n");
    while (IsWindowVisible(window) && !(GetAsyncKeyState(VK_F1) & 0x8000) &&
           (!timeline || used < trace.size()))
    {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
        {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (GetFileAttributesW(L"stop.flag") != INVALID_FILE_ATTRIBUTES) break;
        if (unattended) {
            LASTINPUTINFO now{sizeof(LASTINPUTINFO), 0};
            if (GetTickCount64() >= expires || !GetLastInputInfo(&now) || now.dwTime != idle.dwTime) {
                std::fprintf(stderr,"unattended test stopped by input or deadline\n");
                break;
            }
        }
        const bool foreground = GetForegroundWindow() == window;
        if (activate && !foreground) {
            lostFocus = true;
            std::fprintf(stderr,"not foreground, ending test\n");
            break;
        }
        // Keep file metadata and optional working-set queries out of the
        // time-critical path between the swap-chain permit and the upload.
        const bool reset = GetFileAttributesW(L"reset.flag") != INVALID_FILE_ATTRIBUTES;
        static bool held = false;
        if (reset && !held)
        {
            index = 0;
            if (series) {
                const bool nextMode = GetFileAttributesW(L"immediate.flag") != INVALID_FILE_ATTRIBUTES;
                if (phaseTest) {
                    const auto nextLead = nextMode ?
                        (GetFileAttributesW(L"late.flag") != INVALID_FILE_ATTRIBUTES ? 2050u : 3100u) : 0u;
                    if (nextLead != leadUs) lastDue = 0;
                    leadUs = nextLead;
                }
                if (immediate != nextMode) {
                    immediate = nextMode;
                    origin = slot = 0;
                }
            }
            // Optional paired runs. Change queue depth only at a scene reset.
            const UINT next = GetFileAttributesW(L"depth2.flag") != INVALID_FILE_ATTRIBUTES ?
                2u : initialDepth;
            if (next != depth) {
                CHECK(sc2->SetMaximumFrameLatency(next));
                depth = next;
            }
            std::fprintf(stderr, "scene reset depth=%u\n", depth);
        }
        held = reset;
        // Snapshot residency before touching any input byte. Read-only,
        // outside the measured UpdateSubresource interval, diagnostic runs only.
        long long probeBegin = 0, probeEnd = 0;
        int residentPages = -1;
        if (checkPages) {
            probeBegin = stamp();
            PSAPI_WORKING_SET_EX_INFORMATION locations[imageBytes / 4096]{};
            residentPages = 0;
            for (size_t j = 0; j < imageBytes / 4096; ++j)
                locations[j].VirtualAddress = const_cast<unsigned char*>(bytes + index * imageBytes + j * 4096);
            if (!QueryWorkingSetEx(GetCurrentProcess(), locations, sizeof(locations))) return 5;
            for (const auto& page : locations) residentPages += int(page.VirtualAttributes.Valid);
            probeEnd = stamp();
        }
        long long paceBegin = 0, paceDue = 0, paceEnd = 0, spinBegin = 0;
        // A zero sync interval is not a license to saturate the GPU. Pace
        // the source independently, outside the swap-chain wait measurement.
        if (immediate) {
            const auto now = qpc();
            if (!origin || now - origin > (slot + 1) * freq.QuadPart / 240) {
                origin = now;
                slot = 0;
            }
            auto due = origin + slot++ * freq.QuadPart / 240;
            if (leadUs && syncTick > 0) {
                const auto period = (freq.QuadPart + 120) / 240;
                const auto phase = syncTick - leadUs * freq.QuadPart / 1000000;
                // The next reference can be stale or repeated. Stay close to
                // the last target and skip fully missed periods without bursts.
                const auto floor = lastDue ? lastDue + period / 2 : now;
                const auto limit = floor > now - period / 2 ? floor : now - period / 2;
                due = phase + ((limit - phase + period - 1) / period) * period;
                lastDue = due;
            }
            paceDue = micros(due, freq.QuadPart);
            if (due > now) {
                paceBegin = micros(now, freq.QuadPart);
                if (due - now > guard) {
                    LARGE_INTEGER relative{};
                    relative.QuadPart = -1 - (due - now - guard) * 10000000 / freq.QuadPart;
                    if (!SetWaitableTimer(pacer, &relative, 0, nullptr, nullptr, FALSE) ||
                        WaitForSingleObject(pacer, 100) != WAIT_OBJECT_0) return 5;
                }
                if (guard) {
                    const auto awake = qpc();
                    if (awake < due) {
                        spinBegin = micros(awake, freq.QuadPart);
                        const auto limit = awake + guard < due ? awake + guard : due;
                        while (qpc() < limit) YieldProcessor();
                    }
                }
                paceEnd = stamp();
            }
        }
        const auto waiting = stamp();
        const DWORD status = WaitForSingleObject(ready, 100);
        if (status == WAIT_TIMEOUT) { ++timeouts; continue; }
        if (status != WAIT_OBJECT_0) return 5;
        const auto woke = stamp();
        if (activate && GetForegroundWindow() != window) { lostFocus = true; break; }
        if (unattended) {
            LASTINPUTINFO current{sizeof(LASTINPUTINFO), 0};
            if (GetTickCount64() >= expires || !GetLastInputInfo(&current) ||
                current.dwTime != idle.dwTime) break;
        }
        const auto start = qpc();
        if (measure) gpu.begin();
        if (cover) {
            const FLOAT margin[] = {0.02f, 0.02f, 0.02f, 1.0f};
            ctx->ClearRenderTargetView(target.Get(), margin);
        }
        const auto cleared = stamp();
        ctx->UpdateSubresource(back.Get(), 0, cover ? &crop : nullptr, bytes + size_t(index) * side * side * 4, side * 4, 0);
        if (share) CHECK(publisher.publish(back.Get()));
        if (measure) gpu.end();
        const auto submitted = stamp();
        CHECK(sc->Present(immediate ? 0u : 1u, immediate ? DXGI_PRESENT_ALLOW_TEARING : 0u));
        const auto end = qpc();
        UINT count = 0;
        CHECK(sc->GetLastPresentCount(&count));
        if (timeline) {
            // Stats refer to an earlier displayed PresentCount. Never attribute
            // this sync timestamp to the just-submitted frame unconditionally.
            DXGI_FRAME_STATISTICS stats{};
            const HRESULT hr = sc->GetFrameStatistics(&stats);
            const auto queried = stamp();
            if (FAILED(hr)) stats = {};
            else if (phaseTest && stats.SyncQPCTime.QuadPart > syncTick)
                syncTick = stats.SyncQPCTime.QuadPart;
            trace[used++] = {index, count, depth, timeouts, waiting, woke, micros(start, freq.QuadPart),
                             submitted, micros(end, freq.QuadPart), queried, hr, stats, foreground, immediate, paceBegin, paceDue, paceEnd, leadUs, cleared, probeBegin, probeEnd, residentPages, spinBegin};
            timeouts = 0;
        } else {
            std::fprintf(out, "%lld,%lld,%zu,%u\n", micros(start, freq.QuadPart), micros(end, freq.QuadPart), index, count);
        }
        if (measure) gpu.record(count);
        index = (index + 1) % (static_cast<size_t>(length.QuadPart) / (side * side * 4));
    }
    ShowWindow(window, SW_HIDE);
    if (measure && !gpu.close()) return 8;
    for (size_t i = 0; i < used; ++i) {
        const auto& v = trace[i];
        std::fprintf(out, "%lld,%lld,%zu,%u\n", v.start, v.end, v.source, v.count);
        std::fprintf(timeline, "%u,%lld,%lld,%lld,%lld,%lld,%lld,%u,%u,%u,%ld,%u,%u,%u,%lld,%lu,%d,%lld,%lld,%lld,%d,%u,%lld,%lld,%lld,%d,%lld,%lld\n",
                     v.count, v.waiting, v.woke, v.start, v.submitted, v.end, v.queried, v.depth,
                     d.BufferCount, v.timeouts, v.result, v.stats.PresentCount, v.stats.PresentRefreshCount,
                     v.stats.SyncRefreshCount, micros(v.stats.SyncQPCTime.QuadPart, freq.QuadPart),
                     owner, int(v.foreground), v.paceBegin, v.paceDue, v.paceEnd, v.immediate ? 0 : 1, v.lead, v.cleared, v.probeBegin, v.probeEnd, v.residentPages, micros(guard, freq.QuadPart), v.spinBegin);
    }
    if (timeline && used == trace.size()) std::fprintf(stderr, "source timeline full\n");
    const bool failed = (timeline && used == trace.size()) || std::ferror(out) || (timeline && std::ferror(timeline));
    const int closeStats = timeline ? fclose(timeline) : 0;
    const int closeFrames = fclose(out);
    DestroyWindow(window);
    if (pacer) CloseHandle(pacer);
    CloseHandle(ready);
    UnmapViewOfFile(bytes);
    CloseHandle(mapping);
    CloseHandle(file);
    if (lostFocus) return 7;
    return failed || closeStats || closeFrames ? 6 : 0;
}

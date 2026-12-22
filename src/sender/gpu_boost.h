#pragma once
#include <windows.h>
#include <cstdint>
#include <wrl/client.h>

// Optional per-device request. ABI: NVIDIA/nvapi nvapi_interface.h and
// NV_SET_SLEEP_MODE_PARAMS_V1 (MIT, see docs/NVAPI-License.md).
class CaptureBoost {
    struct Settings {
        uint32_t version;
        uint8_t latency, boost;
        uint16_t padding;
        uint32_t interval;
        uint8_t markers, queue, reserved[30];
    };
    static_assert(sizeof(Settings)==44);
    using SetMode = int (__cdecl*)(IUnknown*,Settings*);
    using Api = int (__cdecl*)();
    using Lookup = void* (__cdecl*)(uint32_t);
    HMODULE dll=nullptr;
    Microsoft::WRL::ComPtr<IUnknown> device;
    bool enabled=false;
    Api unload=nullptr;
    SetMode mode=nullptr;
    int request(bool active) {
        Settings p{};
        p.version=0x10000U | sizeof(Settings);
        p.boost=static_cast<uint8_t>(active);
        return mode(device.Get(),&p);
    }
public:
    CaptureBoost()=default;
    CaptureBoost(const CaptureBoost&)=delete;
    CaptureBoost& operator=(const CaptureBoost&)=delete;
    int start(IUnknown* d) {
        if(!d || dll) return -1005;
        dll=LoadLibraryExW(L"nvapi64.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
        if(!dll)return -1001;
        auto lookup=reinterpret_cast<Lookup>(GetProcAddress(dll,"nvapi_QueryInterface"));
        if(!lookup)return -1002;
        auto init=reinterpret_cast<Api>(lookup(0x0150e828));
        auto done=reinterpret_cast<Api>(lookup(0xd22bdd7e));
        if(!init || !done || init()!=0)return -1003;
        unload=done;
        mode=reinterpret_cast<SetMode>(lookup(0xac1ca9e0));
        if(!mode)return -1004;
        device=d;
        int status=request(true);
        enabled=status==0;
        return status;
    }
    ~CaptureBoost(){
        if(enabled)request(false);
        // Device destruction can invoke NVAPI callbacks. Keep both the
        // initialized API and its backing module alive until after Release.
        device.Reset();
        if(unload)unload();
        if(dll)FreeLibrary(dll);
    }
};

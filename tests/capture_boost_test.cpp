// Optional hardware test. Compile /EHsc /std:c++17 /W4 /WX /MT d3d11.lib.
// No desktop capture or presentation. 77 means the vendor API is unavailable.
#include <d3d11.h>
#include <cstdio>
#include "../src/sender/gpu_boost.h"

static int cycle() {
    CaptureBoost boost;
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
            &device, nullptr, &context))) return 77;
    const auto status = boost.start(device.Get());
    if (status) {
        std::fprintf(stderr, "GPU boost unavailable: %d\n", status);
        return 77;
    }
    if (boost.start(device.Get()) == 0) return 1;
    context.Reset();
    device.Reset();
    return 0;
}

int main() {
    for (int i = 0; i != 6; ++i) {
        const auto result = cycle();
        if (result) return result;
    }
    std::puts("6 device/boost teardown cycles passed");
    return 0;
}
#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <vector>

// Offline only. Paint the local system cursor into a memory DIB. Never move
// the pointer, send input, save image data or open a display capture.
static uint32_t sampledHash(const uint32_t* bgr) {
    uint32_t hash = 2166136261u;
    for (unsigned y = 0; y < 320; y += 2)
        for (unsigned x = 0; x < 320; x += 2)
            hash = (hash ^ (bgr[y * 320 + x] & 0xffffffu)) * 16777619u;
    return hash;
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "Usage: verify_cursor_overlay.exe ordered320.bgra verified.csv\n");
        return 2;
    }
    SetProcessDPIAware();
    FILE* data = _wfopen(argv[1], L"rb");
    FILE* table = _wfopen(argv[2], L"rb");
    if (!data || !table) return 2;
    HDC dc = CreateCompatibleDC(nullptr);
    BITMAPINFO info{};
    auto& b = info.bmiHeader;
    b.biSize = sizeof(b);
    b.biWidth = 320;
    b.biHeight = -320;
    b.biPlanes = 1;
    b.biBitCount = 32;
    b.biCompression = BI_RGB;
    void* pixels = nullptr;
    HBITMAP dib = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
    if (!dc || !dib || !pixels) return 2;
    auto old = SelectObject(dc, dib);
    if (!old) return 2;
    constexpr int bytes = 320 * 320 * 4;
    unsigned matched = 0, seen = 0, previous = 0;
    char line[192];
    while (std::fgets(line, sizeof(line), table)) {
        unsigned seq, idx, id, step, x, y, expected;
        if (std::sscanf(line, "%u,%u,%u,%u,%u,%u,%u", &seq, &idx, &id, &step, &x, &y, &expected) != 7 ||
            seq <= previous || (id != 32512 && id != 32650) || step >= 32 || x > 256 || y > 256)
            return 2;
        previous = seq;
        if (_fseeki64(data, static_cast<long long>(idx) * bytes, SEEK_SET) ||
            std::fread(pixels, 1, bytes, data) != bytes) return 2;
        const auto image = static_cast<uint32_t*>(pixels);
        const uint32_t original = sampledHash(image);
        HCURSOR cursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(id));
        if (!cursor || !DrawIconEx(dc, int(x), int(y), cursor, 64, 64, step, nullptr, DI_NORMAL) || !GdiFlush())
            return 2;
        ++seen;
        if (original != expected && sampledHash(image) == expected) ++matched;
    }
    const bool ok = !std::ferror(table) && seen && matched == seen;
    std::printf("matches %u / %u\n", matched, seen);
    SelectObject(dc, old);
    DeleteObject(dib);
    DeleteDC(dc);
    std::fclose(table);
    std::fclose(data);
    return ok ? 0 : 1;
}

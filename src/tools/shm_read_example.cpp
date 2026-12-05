// ether_stream/tools/shm_read_example.cpp
// 推理进程读取接收端共享内存的最小示例。
// 编译：cl /std:c++17 /EHsc /O2 shm_read_example.cpp /Fe:shm_read_example.exe
// 依赖：无（只用 Win32 API + 项目 protocol.h）。
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cstdio>
#include <cstdint>
#include "../common/protocol.h"

using namespace ether_stream;

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);  // 便于重定向/日志实时观察
    HANDLE hMap = OpenFileMappingA(FILE_MAP_READ, FALSE, kShmName);
    if (!hMap) {
        printf("未找到共享内存，请先启动 receiver.exe。\n");
        return 1;
    }
    unsigned char* base = (unsigned char*)MapViewOfFile(hMap, FILE_MAP_READ, 0, 0, 0);
    if (!base) { CloseHandle(hMap); printf("MapViewOfFile 失败。\n"); return 1; }

    auto* h = reinterpret_cast<ShmHeader*>(base);
    if (h->magic != kShmMagic || h->channels != 4) {
        printf("共享内存头部无效。\n");
        UnmapViewOfFile(base); CloseHandle(hMap); return 1;
    }

    HANDLE hEvent = OpenEventA(SYNCHRONIZE, FALSE, kEventName);
    printf("尺寸 %dx%d，槽位 %d，按 Ctrl+C 退出。\n", h->width, h->height, kShmSlots);

    for (;;) {
        if (hEvent) WaitForSingleObject(hEvent, 1000);
        else Sleep(1000);

        // write_index 是 32 位对齐读；FILE_MAP_READ 视图不可写，
        // 不能用 InterlockedCompareExchange（比较相等时仍会写回 0 → 访问冲突）。
        ::MemoryBarrier();  // 获取屏障：先读索引再读槽像素
        int idx = static_cast<int>(h->write_index);
        if (idx < 0 || idx >= kShmSlots) continue;
        const unsigned char* frame = shm_slot(base, idx);
        printf("帧 seq=%u 槽=%d 首像素(BGRA)=%u,%u,%u,%u\n",
               h->frame_seq, idx, frame[0], frame[1], frame[2], frame[3]);
    }
    // 进程退出时系统自动回收映射，故此处省略 CloseHandle/UnmapViewOfFile。
}

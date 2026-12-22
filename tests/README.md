# LanStream 回归测试

## 编码模式回读 · signed131

以 --jpeg-single-thread 启动空闲发射器，运行 `python tests/check_capture_mcp.py 8791 --expect-single`。正常重启后运行 `python tests/check_capture_mcp.py 8791 --expect-default`。按实际本机端口替换 8791。两次均应拒绝 99 个非法请求。

## 高刷分段回环 · signed127

- 在 MSVC x64 开发者命令行的 tests 目录运行 `cl /O2 /MT /std:c++17 /EHsc /W4 /WX /utf-8 dxjp_vectors_test.cpp ws2_32.lib`，再运行 `dxjp_vectors_test.exe`。保留断言。覆盖 1200、1400 字节载荷和每组 2、4、8 片，包括最后一片不足、非法边界与逐片回退。支持分段的测试机共逐包核对 3,576 份数据。
- `dxjp_loopback_test.cpp` 另验实际套接字、固定目标和完整报文。实验记录中区分发包调用、取图后耗时和源图到检测结果的耗时。未发出的源图也要报告。

## 交帧和 UDP 回环 · signed125

- `src/common/udp_socket.h` 的 `fixPeer` 只接受有效发送套接字、非零端口和单播地址。`src/sender/sender.cpp` 在编码循环前选择，支持原 UDP 路径回退。每片仍是 48 字节头和 JPEG 数据。`dxjp_loopback_test.cpp` 覆盖固定目标、错端口、错地址、重开及原分段路径。
- 在 MSVC x64 开发者命令行的 tests 目录编译 `cl /O2 /MT /std:c++17 /EHsc /W4 /WX /utf-8 /I..\third_party\libjpeg-turbo\include dxjp_burst_test.cpp ws2_32.lib`，保留断言。运行后以 M 行统计。编号 0 至 2 为逐次寻址，3 至 5 为固定目标。每组三种方式分别是双缓冲分散发送、复用已发送区、拼包复制。只在本机回环发送合成数据。
- `ndi_writer_trace.cpp` 的 `--composition` 记录里，kind=1 且 b=1 是被测发射进程的线程切入。按 tid 与 kind=2 配对，裁剪到测量区间。该时长不等于单个线程的纯用户态计算时间。`desktop_handoff.py` 复核桌面更新、桌面时间戳和取图时刻。`capture_boundary.py` 对比中断、两个入帧事件和同一次取图请求。脚本及脱敏数据收在本轮复算包。

## 两个独立图形上下文的测试方法 · signed124

发射器内不需要启用 GPU 探针。下列程序仅在本机受控测试期间运行。它们不读取其他程序的内存，不记录画面，记录文件使用当前工作目录。用 MSVC x64 在 tests 目录执行，建议为每个探针单独准备空输出目录。

```bat
cl /nologo /EHsc /W4 /WX /std:c++17 /utf-8 /O2 /MT gpu_load.cpp /Fe:slice124.exe user32.lib d3d11.lib d3d12.lib dxgi.lib d3dcompiler.lib
cl /nologo /EHsc /W4 /WX /std:c++17 /utf-8 /O2 /MT gpu_contention.cpp /Fe:isolated124.exe user32.lib d3d11.lib d3d12.lib dxgi.lib
cl /nologo /EHsc /W4 /WX /std:c++17 /utf-8 /O2 /MT ndi_writer_trace.cpp /Fe:ndi_writer_trace124.exe advapi32.lib ole32.lib
cl /nologo /EHsc /W4 /WX /std:c++17 /utf-8 /O2 /MT ndi_present.cpp /Fe:pub124.exe user32.lib d3d11.lib d3d12.lib dxgi.lib psapi.lib onecore.lib
```

- `slice124.exe 12 8 12` 跑 12 秒、8 个 CPU 工作线程，每模拟帧 12 条计算指令。加 `half` 选项后变成 24 条，每条只处理上半幅或下半幅。每帧仍显式提交三次。按 F1 或在负载工作目录创建 `endload108.flag` 停止。标准输出为模拟渲染帧时。`load124.exe` 对应首次实测的整幅程序，`slice124.exe` 支持两种负载。
- 仅对负载子进程设置 `LANSTREAM_TEST_LOAD_TIME=1`，启用逐条时间戳。选择 12 条整幅时建议单次 60 秒内，半幅也控制在 60 秒内。结束时核对 `gpu.csv` 和 `gpu_clock.csv`。源程序 `pub124.exe` 使用 `LANSTREAM_TEST_GPU_TIME=1`，文件应和负载分目录。`isolated124.exe` 是不呈现、不采集桌面的替代探针，固定 240 Hz、960 次，带一个整数参数时增加第二设备做离屏裁剪和读回，参数是该设备的 GPU 线程优先级。
- 跟踪程序使用已有 `--composition` 模式，单独给它设置 `LANSTREAM_TEST_SCAN=1` 和 `LANSTREAM_TEST_LOAD_PID`，后者为负载子进程 PID。23501 和 23502 分别表示合成负载和其他匿名上下文提交，23503 和 23504 为完成和不可用记录。23450 和 23451 用于将调度事件关联至匿名上下文和包序号，23452 作废。缺少唯一提交或完成证据的区间舍弃。
- 使用 `flip_hardware.py --subrefresh` 生成单包时间表后，将负载的两张时钟表置于同批根目录的 `loadclock`，执行 `python -B flip_peers.py 批次目录`。输出各组 `peers.csv` 和 `source_peers.csv`。`laterCross` 表示排队后才开始且跨过源图首标记的那条计算指令在排队内的时长。`laterComplete` 仅统计完全落在排队中的后续指令。区间交集只能用来定位时间，不能直接推断硬件独占。
- `mapped_readback_test.cpp` 用 WARP 验证立即回收和延后回收，共 544 帧。待发、被替换、编码器持有及已归还的纹理分别检查，采集线程始终拥有即时上下文。

## 前序图形包的 GPU 时间戳与通知 · signed123

- 仅对自有合成呈现程序增加 `LANSTREAM_TEST_GPU_TIME=1`。在空目录中传入 `frames.bgra present.csv 1 3 timing.csv`，不启用共享纹理。未设置该环境变量时不发时间戳查询。64 槽回收，测量循环使用 DONOTFLUSH。`gpu.csv` 为呈现号、起止时间戳和频率，`gpu_clock.csv` 为前后两轮 D3D12 时钟对与 D3D11 的 QPC 包围采样。校准或时间戳无效时舍弃该批归因。
- 与 `LANSTREAM_TEST_SCAN=1` 的组合跟踪配套。通过 DxgKrnl 178 v1 的本地上下文和进度值关联 450、451 v0，见 [NVIDIA 事件说明](https://docs.nvidia.com/nsight-systems/AnalysisGuide/#dxgkrnl-events)。23450、23451 行的 tid 列为 CPU 序号，a、b 为上下文编号与提交序号。23452 表示该关联不能使用。地址和栅栏原值不落盘。
- 只有源呈现号、翻转前等待、同对象同值信号和相邻图形包一致，且 GPU 时间戳被两个软件事件包围，才拆解单包。450 至首时间戳包含队列和前端等待，时间戳之间也可能停顿，末时间戳至 451 包含通知。相同中断例程只能筛选候选。停发对照和无时间戳复测要单列。
- `tests/readback_cache_test.cpp` 模拟 10,000 次采集和编码交错。`tests/capture_timer_test.cpp` 同时核对 165、240 自动组合及 200、手动覆盖等回退条件。两项均以 MSVC x64、C++17、/O2、/W4、/WX 编译。

## 图形包与翻转提交 · signed122

- `ndi_writer_trace.cpp` 沿用下文的组合跟踪和 `LANSTREAM_TEST_SCAN=1`。只为合成呈现程序的 x64 DxgKrnl Wait v1 与单对象 Signal v2 附加 23244、23245。`tid` 为本段同步对象与栅栏值的匿名等值编号，`a` 为上下文序号，`b` 为提交序号。不得将编号用作线程 ID。23175 按排队上下文匹配 DMA 提交。本轮没有取得该事件，不推断实际执行起点。
- 每对编号需唯一，且必须按各自时间、上下文、提交序号再次核对 20244 与 20245。跨段编号不可比。先对齐源呈现号、翻转包、刷新标记和中断，再核对前序图形包。包未完成期间含排队和通知等待。只凭这段时长不能判断 GPU 执行占比。
- 本轮通过 14 项无效配置与 99 项 MCP 参数检查。`dxgiInlineSubmit` 仅供专用 UDP 高刷对照，默认关闭。

## 翻转与中断服务区间 · signed121

- `ndi_writer_trace.cpp` 使用 `--composition` 并设置 `LANSTREAM_TEST_SCAN=1` 才附加内核 ISR、DPC 及独立翻转执行标记。只用于诊断。处理程序字段为本次跟踪的匿名序号，不保存内核地址。23050、23067、23095 表示中断服务，23066、23068、23069 表示延迟过程。tick 为区间结束，a 为 CPU，b 为 QPC 时长。
- 23101、23102、23103 以呈现号为键，记录独立翻转、MMIO 和包结束。23104 为显示中断标记，23105 记录 DPC 携带的帧时间相对 DPC 的差值。23111～23113 仅用于匹配活跃翻转工作线程。不要把刷新标记当成 ISR 进入时间，也不要把 DPC 与其内部中断的持续时间累加。
- `spare_core_test.cpp` 在独立进程中检查 SMT 同核线程、拓扑不完整、受限掩码和实际应用。`check_capture_mcp.py` 检查包括 `dxgiSpareCore` 在内的 95 种无效参数。

## 刷新中断对齐 · signed120

使用下节的图形跟踪命令和对应的测试窗口。`tests/ndi_writer_trace.cpp` 的 `--composition` 诊断按 Windows 10 19044 x64 的 DxgKrnl 事件版本解析。`etw.csv` 中 20267 的 tid 为呈现号，b 为提交序号。20268 将呈现号关联到显示源。20259 或 20116 保存匹配的 MMIO 事件，20260 为可用时的原始状态值。20181 和 20017 的 tid 为本次适配器编号，分别提供目标中断以及显示源与目标的映射。不要将这些列当作 CPU 线程编号，也不要把事件时间当作屏幕发光时间。仅在测试中按需启用。

`capture_timer_test.cpp` 额外检查自动读回的启用范围和显式覆盖。`mapped_readback_test.cpp` 覆盖行距、排队替换、慢消费者与退出时释放。MCP 对照时显式传 `dxjpMappedReadback=false` 和 `dxgiGpuYield=false` 可强制原读回。

## 独立翻转与专用 UDP · signed119

在 x64 MSVC 开发者命令行从仓库根目录运行以下检查。保留断言，程序只向本机回环地址发送测试数据。

```bat
cl /std:c++17 /EHsc /O2 /MT /utf-8 /W4 /WX tests\capture_rate_test.cpp && capture_rate_test.exe
cl /std:c++17 /EHsc /O2 /MT /utf-8 /W4 /WX tests\dxjp_batch_test.cpp && dxjp_batch_test.exe
cl /std:c++17 /EHsc /O2 /MT /utf-8 /W4 /WX /I third_party\libjpeg-turbo\include tests\dxjp_loopback_test.cpp ws2_32.lib && dxjp_loopback_test.exe
```

- 采集计数检查覆盖实时快照、停止后的完整记录、缺字段与异常计数。
- 组包逐字节对照 1200 和 1400 的片边界、8 片边界、非整片尾部及 4 MiB 输入。
- 回环在两种尺寸下各收 18 个数据报，要求按序、长度和内容一致。退出码 77 表示至少一种尺寸只测到了逐片回退。
- 运行 `tests/check_capture_mcp.py` 检查参数校验。分批测试时分别保存停发结果和实时快照，独立比较桌面合并、主动跳过和队列覆盖。

## 高刷计时与设备退出 · signed118

- 在 x64 MSVC 开发者命令行用 C++17、/EHsc、/W4、/WX、/MT 编译 tests/capture_timer_test.cpp，保留断言。覆盖屏幕与发送目标的双重门槛、缺失接口、请求被拒、实际精度不足、重复获取、释放失败重试和析构。
- 同样编译 tests/capture_boost_test.cpp，链接 d3d11.lib，在支持的显卡上重复创建设备、开启 Boost 和退出 6 次。退出码 77 表示条件不满足，不能记为通过。
- tests/check_screen_capture.py 覆盖 13 个配置冲突。tests/check_capture_mcp.py 连接空闲的本地 GUI，检查无效参数拒绝和状态未改变。只在授权桌面采集测试中启动取图，确认停发后引擎正常退出。
- [签名版短测](../docs/高刷桌面采集.md) 采用同源正反序。避免只看实发 FPS。分别核对独立翻转标记、源图序号与像素指纹、有效检测帧率和模拟渲染速度。

## 素材驻留与刷新边界 · 117

- 在 116 的无人值守模式下，呈现程序默认先读入自己的只读素材。文件超过 1 GiB 或超过当前可用物理内存四分之一时预热会退出。不锁页、不清系统缓存。普通发射器没有这个预热操作。
- 连续测试时可指定 LANSTREAM_TEST_INPUT_PAGES=cold 跳过预热，或设为 warm 预热。显式指定这两个值会在每次提交前查询素材页驻留数，要求 4 KiB 页面。cold 不保证系统文件缓存已冷。计时探针放在等待目标时刻之前。
- 配合合成程序的刷新相位试验时，LANSTREAM_TEST_PRECISE=1 会提前 800 μs 结束粗等待，随后等到相同目标时刻。它会增加 CPU 占用，默认关闭。不能把该组归为通用采集性能。
- 采集图形事件时可为跟踪进程设置 LANSTREAM_TEST_FAULTS=1，同时启用合成追踪。缺页完成记录只保留时刻、线程号、读耗时及字节数。停用时移除变量。以配套项目的 upload_wait.py --rebuild 对齐调度、缺页和呈现包。
- Windows 构建后运行 python -B tests/check_screen_capture.py 核验 12 个冲突或目标缺失条件。测试使用临时配置，不指定发送地址。

## 无人值守短测 · 116

仅独立测试程序 `tests/ndi_present.cpp` 使用。以 MSVC C++17、/O2、/W4、/WX、/MT 编译。自动前台模式要求同时设置 `LANSTREAM_TEST_MODE=cover0`、`LANSTREAM_TEST_FOREGROUND=1`、`LANSTREAM_TEST_SERIES=1` 和 `LANSTREAM_TEST_UNATTENDED=1`。正常启动发射器不会自行覆盖桌面。

- 只在专用、空闲的本机桌面启用。连续静置至少 20 秒且光标不在中心图内才会尝试激活自己的窗口。失败即退出，不模拟输入。调用方在看到 active.flag 后还应核验前台窗口归属再发图。测试进程丢失前台、检测到人工输入、收到 F1 或 stop.flag 时退出，自动模式另设 65 秒截止时间。控制器须在测试程序退出时停发并结束负载。
- 本轮源程序按 240 Hz 更新，2.05 ms 提前量。两端保留停发样本，发送目标依次 200、165、240、240、165、200 FPS，每组约 3.8 秒。使用配套 APP 工程的 desktop_latency.py、source_windows.py 和 short_capture.py 核对。前台呈现 11,867 帧，计分区间有 4,364 次发送。240 FPS 组按实际首尾源图分别缺 79/912、68/910，均未检测到重复图。

## 快速回归 · signed115

常规先回放时间线。解压复核包后运行 `python -B verify115.py --quick`，无需前台测试窗口、手机、鼠标操作或显卡采集。该命令只核对统计决策和限帧结果。完整图形事件分析另用 --replay。

编译 tests/capture_rate_test.cpp 和 tests/dxjp_cadence_test.cpp 后，可分别给 replay114.py 和 throttle115.py 传入 --cpp 加对应测试程序的绝对路径，逐条比较 C++ 判定。使用 C++17、/O2、/W4、/WX、/MT、/utf-8，保留断言。以 foreground 或 final 目录为工作目录。

真机短测只核对改变的路径。165、200、240 FPS 各 1 组，首尾各取一次停发基线，目标占屏 60 秒以内。只对异常档做追加验证。不要用短测宣称长期稳定。

## signed113 归还时机和栅栏

在 x64 开发终端运行下列测试。软件设备分别验证事件和栅栏的 256 张不同图像，检查单次提交、行距、就绪和每一行像素。MCP 使用空闲发射器，非法端口作为最后一道保护。

```text
cl /nologo /std:c++17 /O2 /MT /EHsc /W4 /WX tests/readback_event_test.cpp d3d11.lib
readback_event_test.exe
python tests/check_capture_mcp.py 8791
```

图形跟踪保留 20266。新增 20267 与同一时刻的独立翻转事件配对，仅用于测试窗口。此行 tid 列为源呈现编号，a、b 为本次跟踪的上下文代号与提交序号。配对 21178、20180 使用这两列，排除重复、抢占和残缺事件。不要将 tid 列当成系统线程号。20244 的结束只能表示队列同步包的完成标记，不能将排队时间等同于 GPU 硬件运行时长。

诊断时按 acquired 连接 lifecycle 与 pc。启用提前归还后，成功发送帧的 release、returned 应位于 flushed 与 Map 开始之间。基线在交给编码线程后归还。两者都要核对图像指纹，只有指针事件的帧不参与发送。

## signed112 采集调度

编译并运行 `capture_cpu_test.cpp`，检查异构、同构、受限掩码、单物理大核、保留核心和无效记录。

对空闲 GUI 运行 `check_capture_mcp.py`。新增 12 个失败用例，覆盖两个开关的类型、NDI、非 DXGI 模式、独立复制和优先级冲突。端口故意无效以防发图，检查返回的是选项错误。对每项请求都要确认发射器仍空闲。

实测应在获准发送的测试画面内进行。四组保持相同画质和读回。分别核对 `dxgiPerfCores`、`dxgiGpuYield` 的请求值、运行日志和实际线程号。记录停发基线、源图编号、重复与缺失、原始图像指纹和逐帧检测结果，分开报告线程就绪与系统没有单独交图的情况。不要以帧率计数器代替新图数量。

## signed110 验收范围

`captureMode=1` 和 `3` 可对照 `wgcCropPool`。两者须分别授权。拒绝非布尔值、DXGI 和主动共享的不相容组合。用不合法端口核对合法模式通过前置校验时不会真的发图。启动后核对路径日志，缩小帧池时不允许转到 DXGI。

前台无边框窗口三档、四条路径、两种源提交时机、正反两轮共 48 组已通过输入指纹和 HTP 委托核对。另有 12 组后台指定窗口、6 组预编码收流，均单列。首批 3 组只有呈现事件，不能用于全链路验收。

## WGC 帧池 · signed110

在 MSVC x64 开发环境、项目根目录运行，保持断言开启。

```powershell
cl /nologo /std:c++17 /EHsc /O2 /W4 /WX /MT tests/wgc_crop_test.cpp /Fe:wgc_crop_test.exe
.\wgc_crop_test.exe
```

覆盖 1 到 8192 像素的源边和 1 到 2048 的裁剪边，验证奇数取整、较小窗口补边和原中心不变。对空闲本地 MCP 运行 `check_capture_mcp.py`，当前应拒绝 67 项错误请求。窗口与读回组合需要真实授权的窗口验证。记录内容尺寸、帧池尺寸、传输前指纹、应用端检测框和源图序号。完整与缩小两组均需记录独立停发基线。

诊断日志只在开启 WGC 计时记录时包含 `content` 与 `pool`。状态值用于检查请求，尺寸日志与图像指纹用于检查实际效果。

## GPU 事件与读回时间 · signed108

在 MSVC x64 开发环境中保留断言，从项目根目录运行。

```powershell
cl /nologo /EHsc /W4 /WX /std:c++17 /O2 /MT tests/readback_event_test.cpp /Fe:build/readback_event_test.exe d3d11.lib
./build/readback_event_test.exe
```

用 D3D11 WARP 测试 321×319 的 256 张不同图像，按 RowPitch 逐行核对。覆盖拒绝空上下文、延迟上下文、重复初始化和重复提交。遇到超时先看机器负载，测试会报告失败。

对已启动且空闲的本机服务运行 `python tests/check_capture_mcp.py 8791`，将 8791 换成本机服务端口。47 项拒绝测试均须保持停发。再用实际授权的视频源对照。确认事件日志出现 readback event enabled，并另查 retired 或 unavailable。统计完成事件之前的等待、Map 和后续交接，比较整段取图到像素可读以及源画面到结果。单看 Map 会把转移到事件上的等待漏掉。

代码入口为 src/sender/readback_event.h、src/sender/sender.cpp 和 src/automation/desktop_jobs.h。事件只由采集线程提交和回收，超时后本轮不再复用。映射成功才允许读取。

## 映射表面生命周期与刷新时机 · signed107

开发机用 MSVC x64 在仓库根运行下列命令。保持断言开启，测试使用本地 WARP 设备，不读取桌面，也不发送画面。

```powershell
cl /nologo /EHsc /W4 /WX /std:c++17 /O2 /MT tests/mapped_readback_test.cpp /Fe:build/mapped_readback_test.exe d3d11.lib
./build/mapped_readback_test.exe
```

覆盖 193、320、352、512 四种边长，逐行核对实际步长、三张表面同时占用、排队替换、跨线程取像素和退出清理。对已经启动且空闲的开发用 MCP 运行 check_capture_mcp.py 可检查错误参数会不会误启动采集。

前台测试沿用下一节的授权和退出方式。仅在固定 240 Hz 测试屏上，另设置 LANSTREAM_TEST_PHASE=1，在 immediate.flag 存在时触发 reset.flag。缺省目标提前 3100 µs，存在 late.flag 则提前 2050 µs。每次重置后确认 timing.csv 的 lead_us 和 interval，排除过渡帧。clear_end 用于拆开清屏调用与更新测试纹理的主机时间。提前量只控制模拟器，不写进发射器或游戏。

同一个源节奏内比较三种读回，顺序反转再跑一轮。每批都要有停发前后基线。独立复制把部分等待放到编码线程，映射读回把部分内存访问放进编码。对比取图到编码可用、发送起点、首包调用返回和最终结果，不把单独的 Map 调用时间当作总收益。签名测试时每批九组约 145 秒。负载工具 load52 的持续时间上限为 420 秒，建议每进程最多连续跑两批，预留前台确认和停发基线时间。

## 前台交换链与刷新相位 · signed106

仅限在获得同意的独立测试桌面运行。测试源参数与下节一致，必须传入详细计时输出。设进程环境 LANSTREAM_TEST_MODE=cover、LANSTREAM_TEST_FOREGROUND=1 和 LANSTREAM_TEST_SERIES=1。先显示开始提示，手动点提示使其成为前台。激活失败会超时退出。F1、stop.flag 或切离窗口可停。退出后才统一写出计时记录，勿强杀进程。

在测试目录等待 active.flag，再用 reset.flag 的上升沿重置测试图。重置时若存在 immediate.flag，模拟器按定时器提交，缺省为同步提交。下一次重置前先撤销 reset.flag。切换后丢开过渡帧再计分，按 timing.csv 每帧的 interval、owner 和 foreground 核对。保持同一交换链，固定深度、缓冲数、读回方式与测试素材。只对发射器 fastWake 做配对。按钮与开关均不会改变其他游戏的交换链。

诊断记录中 20266 表示指定源的 DxgKrnl 266 事件。按同一来源、Present ID 与 Win32k 标志匹配，再检查 DWM 更新和桌面取图顺序。发射前后也要记录停发窗口。高分辨率定时器与显示同步是两只时钟，建议先对齐刷新相位再比较算法，不能将某批缺图全归于发射器。

## 呈现时机和翻转标志 · signed105

独立测试源 ndi_present.cpp 使用 D3D11 交换链。输入文件为逐张连续的 320×320 BGRA8 数据。请在空目录使用，传入 frames.bgra、present.csv、1、3、timing.csv。前两项为输入和输出路径，后面分别是队列深度、缓冲区个数和详细计时文件。输出必须是新文件。测试期间按 F1 可停止。选择无边框会暂时覆盖主屏，不修改显示器参数。不要在普通用户的前台任务中自动启动。

|进程环境 LANSTREAM_TEST_MODE|窗口|源端提交|
|---|---|---|
|省略或 small|320×320|同步间隔 1|
|cover|覆盖主屏，中心原像素|同步间隔 1|
|small0|320×320|高精度定时，目标 240 Hz，间隔 0，允许撕裂|
|cover0|覆盖主屏，中心原像素|同 small0|

测试端必须支持所选模式。定时等待在 wait_begin 之前，交换链许可由 wait_begin 到 wait_end 表示。只有原小窗口同步模式可与 LANSTREAM_TEST_PUBLISH 联用。评估普通桌面采集时清除该变量。固定单路桌面 DXGI，不同时拉取窗口纹理。

图形跟踪使用 ndi_writer_trace.exe 加发射进程 PID、输出目录、--composition、模拟窗口进程 PID 和当前会话的 DWM PID。只在有权限的测试环境中运行。停发基线也可用模拟窗口 PID 作为首项。跟踪就绪后写 etw.ready，结束时在该目录创建 done。丢事件、时钟不一致或图像指纹未知时不要合并结果。

Windows x64 的 Win32k TokenStateChanged 版本 1 记录为同一时刻的两行。301 的 a、b 为 Present ID 和状态，302 的 a 为同一 ID，b 的高位是状态左移 2 位，低两位依次为 IndependentFlip 与 SkipIndependentFlip。校验成对事件后才能按状态 3 统计。不要用窗口尺寸推定独立翻转。

## 第二版指针周期预测 · signed103q

dxgi_merge_test.cpp 增加相位残差 ±800 µs、截止点上限、重复消费和重新配置测试。沿用原命令。指针驱动测试与被动观察不能合并。主动移动请在专用测试机和受控窗口内完成，人工输入优先。复算只需导出的时间戳和指纹。不要按 API 成功次数统计有效 FPS。

新增的 client_surface_test.cpp 仅用于自有 ndi_present 320×320 测试窗口。检查 PID、窗口类、标题、可见性与客户区尺寸，不向手机发图。Win10 x64 开发者命令行在项目根目录编译。窗口运行时，将 PRESENTER_PID 设为源进程 PID，分别用 blit 或 print 采样约 5.2 秒。最后一个参数必须是新文件路径。F1 中止。PrintWindow 属同步调用，需在独立观察进程外设置超时。保留源 present.csv、timing.csv 与对应 ETW，同一指纹连续不变时不重复计数。

~~~bat
cl /nologo /W4 /WX /O2 /MT /EHsc /utf-8 /std:c++17 tests\client_surface_test.cpp user32.lib gdi32.lib
client_surface_test.exe %PRESENTER_PID% blit blit.csv
client_surface_test.exe %PRESENTER_PID% print print.csv
~~~

## 指针周期预测 · signed103

沿用下方的 dxgi_merge_test 和 check_capture_mcp.py 测试命令。回放参数是 QPC 10 MHz 的 pointer.csv。单元测试覆盖固定等待、7 间隔预测、规则输入相位、过期、未来时间与密集指针回退。MCP 参数用布尔值，禁止两种保护同时开启、非 DXGI、非专用 UDP、缺少 dxjpCadence 等无效组合。

三种模式对照时，记录采集生命周期和计分窗口，不要把预热时的累计数与计分段逐帧数混用。检查低于屏幕刷新率时两种模式的所有等待均为零，并比较同一输入顺序下的源 ID 缺口、未达到目标帧数的缺口、源画面至检测的延迟和渲染 FPS。

## 单路采集检查 · signed102f

在项目根目录的 x64 Native Tools 终端执行。第一条生成单元测试程序，第二条执行。可在第二条命令后追加一次或多次 pointer.csv 路径，回放功能以 QPC 10 MHz 记录为输入。回放只验证状态机，不测真实延迟。

```bat
cl /nologo /EHsc /W4 /WX /utf-8 /std:c++17 /O2 /MT tests\dxgi_merge_test.cpp
dxgi_merge_test.exe
```

另在本机空闲的桌面 MCP 上用 python tests/check_capture_mcp.py 端口号 验证非法参数。该检查不启动采集。实际对照按同一刷新率、同一输入顺序、常规与防合并交错进行。同时记录停发渲染 FPS 和每张源图上传时刻，复核窗口重复和缺口。

## 采集观察与 JPEG 原图复用 · signed101

以下在项目根目录的 x64 Native Tools 命令提示符中执行。SDKINC 指向 Windows SDK 的 Include 版本子目录。生成的命令行工具仅供开发测试。验证断言不能定义 NDEBUG。

~~~
cl /nologo /EHsc /WX /W4 /std:c++17 /O2 /MT /utf-8 /external:W0 /external:I"%SDKINC%\cppwinrt" tests\capture_observer.cpp
cl /nologo /EHsc /WX /W4 /std:c++17 /O2 /MT tests\jpeg_repeat_test.cpp
jpeg_repeat_test.exe
cl /nologo /EHsc /WX /W4 /std:c++17 /O2 /MT /utf-8 /DJPEG_REPEAT_CORPUS /Ithird_party\libjpeg-turbo\include /Fe:jpeg_corpus.exe tests\jpeg_repeat_test.cpp third_party\libjpeg-turbo\lib\turbojpeg-static.lib user32.lib
jpeg_corpus.exe pixels51.bin
capture_observer.exe reference pixels51.bin > inner101.csv
capture_observer.exe <PID> desktop observe.csv
capture_observer.exe <PID> pull observe-other.csv
~~~

- pixels51.bin 为本地连续 320×320 BGRA 帧，取与主路指纹清单相同的顺序。真实图片不随仓库分发。测试把每张图再提交一次，比较复用 JPEG 与重新串行编码的字节，并验证单个分量变化、行填充及槽位寿命。
- 观察命令每次只运行一条。将含尖括号的 PID 占位整体替换为 tests/ndi_present.cpp 测试窗口的进程号。只允许该窗口类、标题、尺寸、可见状态及 PID。desktop 读桌面相应区域，pull 另建 WGC 帧池。两者只记录时间与指纹，不发图。使用空的输出文件名路径，F1 或工作目录内创建 observer.stop 可结束，最长约 60 秒。
- 计分前检查观察记录是否覆盖全窗口，边缘有系统边框时只用内区指纹作时间配对。主路要求完整输入。联调 bands.csv 的 reused=1 表示逐字节一致后复用，计分仍按重复处理。先停止发射再分析日志。

## 窗口缓冲与分片诊断

- 仅在指定窗口、traceInput、LANSTREAM_WGC_TIMING=1 同时开启并且成功建立时间记录时，LANSTREAM_WGC_BUFFERS 可设置为 1、2、3，其余值用 2。启动前设置，读 path.log 的 WGC buffers 行核实。帧池最多取相应次数，源程序的交换链不变。
- LANSTREAM_BAND_TIMING=1 且开启专用 UDP 输入追踪时，.bands.csv 最后五列依次为 maxWriteUs、writePart、maxPrepareUs、preparePart、sendCycles。前两列为同一帧内 sendTo 调用最大墙钟微秒数和片号，随后两列为相邻调用间准备工作的最大微秒数和片号。片号从 1 开始，0 表示无非零观测。末列为线程周期差，查询失败为 0。只统计成功调用。采集点会带来少量额外开销。调用包含调度等待，不能把一次长调用归因于网络或驱动。

## 主动共享 v2

在 x64 开发终端从仓库根目录运行。需要硬件 D3D11 和 D3D12。

    cl /nologo /EHsc /W4 /WX /std:c++17 /O2 /MT /utf-8 tests/shared_surface_test.cpp user32.lib d3d11.lib d3d12.lib dxgi.lib
    shared_surface_test.exe

检查无发布者、尺寸不符、重复读端、暂停后重连、两次各 32 帧的像素和顺序。按下文编译 ndi_present，测试进程设置环境变量 LANSTREAM_TEST_PUBLISH=1，关闭功能需删除该变量。使用独立输出目录，输入连续 320×320 BGRA 帧。对照时两组都启用发布能力，模式 3 不申请共享纹理。

    ndi_present.exe frames.bgra present.csv 1 3 timing.csv

切换时先停发再重开。核对进程保持存活、没有整屏回退。对照方法见[高刷桌面采集](../docs/高刷桌面采集.md)。signed95 共享模式采集日志在缓冲填满或正常停发后写出。完整报表需同时保留每帧输入指纹、源上传时间、两端校时和手机检测结果。

## WGC 停顿复测与调度跟踪

在下方命令最后增加同一桌面会话的 DWM 进程号，记录合成线程调度和图形队列。

    ndi_writer_trace.exe SENDER_PID TRACE_DIRECTORY --composition PRESENTER_PID DWM_PID

仅解析已核验的本机事件布局。10010/10012 标记合成区间，20178/21178 区分普通提交和呈现，20180 为完成，22180 不作正常完成。a 为本次记录的上下文序号，低两位 1/2/3 表示呈现程序、合成器、发射器，b 为提交序号。结合 APP 项目 tools/benchmark/wgc_queue.py 复算，核对配对覆盖率。队列包的提交到完成包括等待，不等同于 GPU 执行时间。

开启 WGC 计时会另存 .wait90.csv。仅记录超时、空池、替换旧帧或拒绝过期画面的事件。begin 用微秒，wake 和 callback 用 QPC，firstRelative 与 relative 用 100 ns。limit 是申请值，实际阻塞须用时钟差。status=258 且 updates>0 表示超时后取帧成功，expired=1 表示取到后因过期放弃。

## WGC 合成与回调定位

在 x64 开发终端编译下方 ndi_writer_trace。测试源须使用单一交换链并按 GetLastPresentCount 记录帧编号。启动带追踪的发射器前设 LANSTREAM_WGC_TIMING=1。需要 GPU 时间戳时同时设置 LANSTREAM_COPY_TIMING=1、开启独立复制。需要编码就绪时刻时加 LANSTREAM_BAND_TIMING=1。仅限诊断。配置旁的 .wgc.csv 每 64 条刷盘，运行中可能缺最后一段，不能据此统计正式丢帧。

    ndi_writer_trace.exe SENDER_PID TRACE_DIRECTORY --composition PRESENTER_PID

与下方 --schedule 同样使用 etw.ready / done。要求 ETW 权限，Windows 10 x64 本机事件布局，短时单次记录。核对 lost、stop、read 均为零，核对 201、301、196 覆盖率，不能将缺失事件算为零时延。201 是指定源进程呈现标记，301 是对应状态，196 是表面更新。10013/10014 为同线程 DWM Render 起止。只记录调度、时钟和阶段元数据。

acquired 是微秒，callback、wake、got、drained、selected、request、resource、calCpu、calBegin、calEnd 是 QPC。relative 单位为 100 ns，不能直接代表源图。calGpu 使用复制队列时钟。按 acquired 关联采集跟踪，按 seq 加 acquired 关联复制。serial 连续、stable=1、updates=1 且回调落在本次采集范围才估算唤醒延迟。仅有 CPU 纹理接口不能证明像素已经就绪。APP 项目 tools/benchmark/wgc_timeline.py 可结合 desktop_latency.py 导出逐帧区间。

## 专用 UDP 编码与线程调度

在 x64 开发人员命令行编译，无需管理员权限运行编码一致性检查。输入为未压缩 320×320 BGRA 拼接文件，也可省略文件只跑随机边界集。

    cl /nologo /std:c++17 /O2 /MT /EHsc /W4 /WX /utf-8 /Ithird_party/libjpeg-turbo/include tests/jpeg_bands.cpp third_party/libjpeg-turbo/lib/turbojpeg-static.lib
    jpeg_bands.exe frames.bgra

通过桌面 MCP 启动带追踪的专用 UDP 发射器，jpegRestart=true，traceInput=true。启动桌面程序前设环境变量 LANSTREAM_BAND_TIMING=1。配置文件旁的 .bands.csv 在发送完成后记录，每 64 帧刷一次。仅联调启用，普通模式不写入该文件。LANSTREAM_BAND_BASELINE=1 在追踪模式下临时关闭接管，移除后恢复默认。串行或回退帧没有分段时刻，不能当作零耗时帧。attempts 大于 1 要单列。

    cl /nologo /std:c++17 /O2 /MT /EHsc /W4 /WX tests/ndi_writer_trace.cpp advapi32.lib ole32.lib
    ndi_writer_trace.exe PID TRACE_DIRECTORY --schedule

使用具备 ETW 会话权限的终端，PID 为发射子进程。--schedule 只启用线程、上下文切换、调度事件，按发射器线程筛选。etw.ready 出现后再计量，结束时在追踪目录创建 done 并等待工具退出。必须检查丢事件数为 0。用 QueryPerformanceFrequency 把 tick 换为微秒，与 .bands.csv 的 steady_clock 对齐。上下半幅同时执行，不相加。joined 减去两者较晚的结束时刻是合流开销。lowerTid 与 mainTid 相同且非零表示主线程接管。

在 Visual Studio 2022 的 x64 开发人员命令提示符里，从仓库根目录执行。

```bat
cl /nologo /std:c++17 /EHsc /utf-8 /O2 /W4 /WX /MT tests\frame_reassembly.cpp /Fo:"%TEMP%\LanStream-frame-test.obj" /Fe:"%TEMP%\LanStream-frame-test.exe"
"%TEMP%\LanStream-frame-test.exe"
```

测试覆盖分片顺序、重复分片、不同来源的相同帧序号、元数据冲突、超时和序号回绕后的淘汰。通过时进程返回 0。

实机验收使用相同的动态画面和编码参数。延迟从 DXGI 取得新帧计到接收端发布共享内存。单机可直接对比同一 QPC 时钟的记录。双机可由接收端在帧发布后发回确认，让发送端用自己的时钟计算包含确认回程的耗时上界。记录首帧和稳态结果，连同帧率、异常数、CPU 时间及私有内存一起比较。

双机若使用独立时钟逐帧相减，需要先校准两端时钟并报告校准方法。

## 左右移动证据

```bat
cl /nologo /std:c++17 /EHsc /utf-8 /W4 /WX tests\drift_evidence.cpp /Fo:"%TEMP%\drift.obj" /Fe:"%TEMP%\drift.exe"
"%TEMP%\drift.exe" < NUL
```

内置断言覆盖单向移动、反复微动和双向行程边界。无输入时打印 0 0 0。回放时先按标定得到的 HID 设备及测试时间窗过滤 hid.csv，每行输入一个横向原始增量。输出三个整数表示向左最大行程、向右最大行程、双向行程是否通过。松键测试只统计按下至松开这一段，松开后的位移单独判定。

## 双人遮挡测试窗口

开发测试程序 `fusion_scene.cpp` 使用现有 WIC 读取和 Raw Input 记录，不进入发布 EXE。只用于 klbq 验证集 640×640 的 00177.png，人物坐标及遮挡物位置与这张图绑定。程序不连接手机，不自行发送点击和位移。

```bat
cl /nologo /W4 /O2 /MT /utf-8 /EHsc /std:c++17 /Fe:bin\fusion_scene.exe tests\fusion_scene.cpp src\automation\target_scene.cpp /link gdi32.lib user32.lib ole32.lib windowscodecs.lib winmm.lib dwmapi.lib
```

在单独的空目录启动。原场景只传 00177.png 的绝对路径。独立运动场景按顺序传 00177.png、10257.png、10255.png 三个绝对路径，代表双人原图、站姿、低姿态。启动后会暂时把指针限制在测试窗口，退出时释放，F1 可中止。外层控制器必须监测窗口进程并在退出时立即关闭手机输出和收流。

1. 等 ready 文件。手机输出关闭，单独校验盒子位移。创建 identify，检查 device.txt 确认唯一目标设备。
2. 用正常发送引擎发送中心 320 区域。确认有两个身体框和头框。禁用自动点击、开镜、压枪，按键设置只允许类别 0 和 2。创建 go 并开始闭环。每个 HID 计数反馈 0.35 源像素。
3. 等 done 后关闭输出并停止收流，再保留至少一秒，创建 stop。hid.csv 保存全部设备事件，scene.csv 保存窗口阶段和中心位置。单轮最多 45 秒，退出码 0 才算场景完成。
4. 手机项目 docs/141-smart-fusion.md 记录测试约束与离线判据。现有双帧率调参、闭环和松键测试会覆盖按键配置，不可用来替代本项。
5. 独立运动版对应手机项目 docs/142-pose-crossing.md。用 audit_fusion_scene.py 的 --motion 模式检查 e-smart-144 和 e-smart-165，接近重合时保留未知身份。检查真实头身配对与按键请走正常发送路径。

## 扩展对照

给三个图片路径后追加 `--compare`，独立运动场景延长到 12.2 秒，在姿态切换后加入双人原图、部分遮挡、恢复与慢速横摆。仅在用户同意静置键鼠时运行。手机工程 tools/tests/compare_key_motion.py 分析 motion 开头的各轮目录，保留原始 hid.csv。用同一模型和阈值，分别发送 JPEG 88 的标准与增强模式。详情见手机项目 docs/144-enhanced.md。

## 类别检查

在 x64 编译环境运行以下命令。此测试不打开设备，不发鼠标指令。

```bat
cl /nologo /W4 /WX /O2 /MT /utf-8 /EHsc /std:c++17 /Fe:bin\bench_category.exe tests\bench_category.cpp && bin\bench_category.exe
```

固定场景要求可用类别 2。诊断包括类别数不足、类别禁用、格式不兼容。未知类别总数允许继续进行画面检查。


## 采集跟踪 CSV 兼容性

在独立的构建目录用 MSVC C++17 编译 tests/capture_report_test.cpp。第一个参数必须为尚不存在的临时 CSV 文件，后面可追加只读的真实 CSV。用例覆盖 16/19 列、缺列、额外列、空值、非法时刻和缺失长度。退出码 0 表示通过。只处理采集跟踪，不读取设备配置。

## NDI 滤波

在 x64 开发人员命令提示符执行，保留断言。覆盖非对齐行、非整块宽度、边界、第四通道与逐字节标量对照。

```bat
cl /nologo /std:c++17 /EHsc /utf-8 /O2 /MT /W4 /WX tests\ndi_filter_test.cpp /Fo:"%TEMP%\ndi-filter.obj" /Fe:"%TEMP%\ndi-filter.exe"
"%TEMP%\ndi-filter.exe"
```

## NDI 自适应读回

使用 MSVC x64 编译 tests/ndi_readback_test.cpp，开启 C++17 并保留 assert。验证命中抵消、连续超时、阻塞分支、探测周期、350 微秒边界和恢复。它只验证状态机，不启动屏幕采集或联网。真实 GPU 对照还需核验 pc_sender_status 的两个布尔值，分别记录采集读回占用、游戏渲染帧时间和接收端完成情况。

使用同一编译参数运行 tests/ndi_copy_test.cpp。覆盖 16 种地址偏移、短输入、分块边界、非整块尾部和实际图像尺寸，逐字节比较输入、副本和前后保护区。

## DXGI 跨设备复制探针

仅在本机测试。程序获取主屏一帧，将中心 320×320 复制到读回堆，不映射、不落盘、不发送。成功退出仅表示栅栏正常完成，未验证像素内容或性能。

```bat
cl /nologo /std:c++17 /EHsc /W4 /WX /MT tests\ndi_dxgi_copy_probe.cpp d3d11.lib d3d12.lib dxgi.lib
ndi_dxgi_copy_probe.exe
```

## NDI 桌面呈现对照

在 x64 Visual Studio 开发人员命令行中，从仓库根目录执行

```bat
cl /nologo /EHsc /W4 /WX /std:c++17 /utf-8 /O2 /MT tests/ndi_present.cpp d3d11.lib d3d12.lib dxgi.lib user32.lib psapi.lib onecore.lib
ndi_present.exe frames.bgra present.csv [1|2] [2|3] [timing.csv]
```

三个可选参数依次为最大排队帧数（默认 2）、交换链缓冲数量（默认 3）和附加时序 CSV。启用时序时，内存预留 131,072 行，退出时再写入两份 CSV。文件路径必须不同且不存在，记录到上限或写入失败均返回错误。传 1 时，可在工作目录创建 depth2.flag，下一次 reset.flag 重置场景时切到 2，移除后再次重置回 1。仅影响测试程序。输入为连续 320×320 BGRA 原始帧，输出 CSV 路径须未被占用且文件不存在。程序在屏幕中央逐帧垂直同步呈现，按 F1 中止。比较同一时间窗的 Present 返回数、DXGI 采集数与 NDI 提交数。Present 返回不保证画面已被桌面合成器交付。


## 发送线程追踪（仅联调）

Windows x64 管理员终端，在开发人员环境中运行。填入 pc_sender_status 返回的发射子进程 PID 和本次新建的空目录。

```bat
cl /nologo /std:c++17 /O2 /EHsc /W4 /WX tests/ndi_writer_trace.cpp advapi32.lib ole32.lib
ndi_writer_trace.exe PID TRACE_DIRECTORY
```

启动前先让手机接收 NDI。工具短时启用系统 ETW 调度和网络事件，内存中筛选发射进程，仅写时间戳、线程号、事件类型和调度或网络元数据。etw.ready 出现后开始计时，创建 done 文件后结束，最长约 40 秒。不要强制结束追踪工具。丢事件、无权限或已有同名文件都不能作为有效样本。按本机事件模板验证 AFD 1003 和 TCP 10 的长度及字段，禁止混用其他架构的布局。

此工具用于验证 pc_ndi_io_wake 的实际效果。正式客户端只在明确调用时进行约 650 ms 的 PID 限定采样，无需持续运行此工具。

## 采集通知对照

先运行 ndi_present.exe。使用带 C++/WinRT 的 Windows SDK，在 x64 开发者命令行编译。每次仅测一个接口，约 6.5 秒。F1 停止。WGC 可能有系统边框，不操作光标或保存图像。不要把 WGC 系统时间当作 DXGI 呈现时间，也不要把事件数量当作有效帧数。

```bat
cl /nologo /std:c++17 /EHsc /utf-8 /O2 /MT /W4 /WX /external:anglebrackets /external:W0 tests/ndi_capture_events.cpp d3d11.lib dxgi.lib user32.lib windowsapp.lib
ndi_capture_events.exe wgc wgc.csv
ndi_capture_events.exe dxgi dxgi.csv
```

完整 NDI 开发对照可单独在启动进程设置 LANSTREAM_WGC=1。检查 WGC cursor=off 以及后续无 switching to DXGI。WGC 时序中的 present 为取帧标记，updates=2 代表主动丢弃一个池内旧帧。默认均不设置。开启 traceInput 与独立复制时可通过 LANSTREAM_COPY_TIMING=1 记录 .gpu.csv。按 seq 和 acquired 同时关联，先用整数取 endTick−startTick，再除 tickHz。驱动不支持时无有效行，不代表耗时为零。

## NDI UYVY 逐字节对照

在 x64 Native Tools 命令行，从项目根目录编译。需要支持 AVX2 的测试机，返回 2 表示缺少指令集。不要对整个程序添加 /arch:AVX2。

```bat
cl /O2 /EHsc /W4 /WX /MT /std:c++17 /nologo /utf-8 /Fo:bin\ndi_uyvy_test.obj /Fe:bin\ndi_uyvy_test.exe tests\ndi_uyvy_test.cpp
bin\ndi_uyvy_test.exe
```

## 桌面采集 MCP 参数检查

启动签名版 GUI，确认本机 MCP 空闲且未在发射。使用实际的服务端口运行 `python tests/check_capture_mcp.py 8791`。配置了令牌时可从当前进程的 LANSTREAM_MCP_TOKEN 读取。该测试核对桌面工具的结构和 11 项拒绝逻辑，附加无效端口防止误启动发射。tests/mcp_roundtrip.bat 使用基础服务，不包含 GUI 注册的桌面作业，单独验收。

请帮我在当前 AI 客户端配置 LanStream 桌面 MCP。手机负责日常主控，电脑负责发画面和经我授权的联调。
1. 在当前客户端查找用户级 MCP 设置，保留现有服务器。新增或更新名为 lanstream 的 HTTP MCP 服务，地址 {{URL}} 。这是本机回环地址，服务路径必须保留 /mcp。不要把 HTTP 端点当作 stdio 命令。
2. 若桌面服务设置了令牌，用客户端的安全凭据功能提供 Authorization 的 Bearer 令牌。不要输出令牌、上传配置或把手机 Token 当作桌面 Token。不要擅自开放防火墙或改变监听范围。
3. 服务未启动时提示我在「自动化」页点「启动服务」。使用客户端原生 MCP 初始化并刷新 tools/list，先只调用 pc_status、pc_sender_status、pc_bench_status。若手机已连接，再用 pc_phone_call，参数 {"name":"app_status","arguments":{}}。需要连接手机时调用 pc_phone_connect，host 必须填手机实际 IPv4，port 填手机 MCP 网关端口。缺少地址时请询问我。报告工具可用性、手机版本、连接和当前任务。客户端不支持 HTTP 时说明缺失能力，未经允许不要安装软件。
4. 配置结束即停。未获我明确授权，不启动采集、发射、调参、ROOT 或鼠标测试，不更改手机设置。不要假定电脑是 165 Hz 或模型固定为 320。
5. 若之后我明确要求性能评估，先确认手机前台、选好模型、已停流、鼠标输出关闭、图片已配置。调用 pc_bench_start，参数 {"mode":"assess","seconds":300,"qualityFloor":80,"compareRoot":false}。手机已有 ROOT 开关也会影响评估，先核对。画质最低 70，所有测试不超过 240 FPS。轮询 pc_bench_status 到结束，必要时 pc_bench_stop 并检查恢复。分别报告目标、实发、完成、P95、掉帧和建议。达到上限只写「通过 240 FPS」，不要推断更高值。

## NDI® 与专用 UDP

[NDI 官网](https://ndi.video/) · NDI® is a registered trademark of Vizrt NDI AB.

- 手机负责日常主控。确认用户允许局域网发布后，pc_sender_start 可传 {"protocol":"ndi","crop":320,"fps":165}。crop 应为当前模型边长，未提供时从手机读。NDI 源为 LanStream。pc_sender_status 检查协议和进程。pc_sender_stop 只停止由 MCP 启动的发射。
- 手机端 ndi_sources 返回局域网完整名称。用 stream_start 传 {"protocol":"ndi","source":"实际完整名称"}。等待 stream_snapshot 有新鲜且尺寸匹配的图像后再调用 inference_start。stream_stop 同时停止推理和接收。选 UDP 时恢复端口和质量设置，NDI 不使用 JPEG 质量参数。
- NDI 自动批测使用临时源 LanStream-test-数字，只连接本组同名来源，避免同网段串流。手动发射和 pc_sender_start 仍使用 LanStream。
- 自动测试示例 pc_bench_start 传 {"mode":"throughput","protocol":"ndi","rates":[120,144,165,200,240],"sampleSeconds":60}。比较协议时单独再跑 protocol=udp。pc_bench_status 等 running=false，再检查 passed 和各窗口。NDI 仅支持 throughput 和 modes。throughput 可以缩短采样时长，短测不代表热稳定。MCP 只报告手机阶段耗时，跨机绝对延迟需另外校时和记录序号。同名测试源不唯一时自动中止。

- NDI 首帧超时会重启本次测试创建的 sender 并重新搜索同名来源，最多重试两次。出现 sender_retry、ndi_retry 时取最后一次发射日志，并核对序号与手机时间。NDI 不会应用 JPEG 增量解码。双网卡环境以实际接口计数验证路径。tools/tests/compare_streams.py 可用 AIM_BENCH_ROOT=1 启用本次 ROOT 对照。

### 跨帧率与检测结果复测

- 性能对照默认使用 165、200、240 FPS 三档，用户界面可选范围不变。每档停止上一次测试创建的发送端，再创建新实例。首档、声明帧率和当前目标帧率保持一致。记录实际发送数、完成数、计时范围、预热、协议、重复次数及发送实例首档。确认旧实例已退出，避免连到旧源。
- 只改同一实例的帧率参数，后续帧的带宽和检测结果可能仍受首档影响。2026-12-17 有线实测中，实际均发 165 FPS，首档 165 时两轮接收为 49.11 / 49.04 Mbps，首档 240 时为 44.99 / 44.87 Mbps。本结果来自独立 SDK 离屏对照，仅用于说明为什么要隔离实例。不要把带宽降低直接当成无损性能收益。
- 重现检测差异时同时固定画面顺序，包含预热与重复帧。仅对照相同文件集合会漏掉前后帧关系。输入指纹只用于已知、无重复的测试图。遇到未知指纹保留整轮耗时和缺帧，另行标明不可比较的图片数。原始日志、模型标识和本地文件路径仅保存在测试机。

## 可选 ROOT 对照

- 在用户明确授权的测试中，pc_bench_start 可发送 `{"mode":"throughput","protocol":"ndi","rates":[165],"sampleSeconds":30,"rootLowLatency":true}`。UDP 可将 protocol 改为 udp。省略 rootLowLatency 仍使用系统调度。仅 throughput 和 matrix 接受此参数。测试前检查手机前台、输出关闭、未收流、目标图已配置且无同名源。
- 轮询 pc_bench_status，检查 root_observed 事件、passed、restored 或 completed。手机 app_status.stream.rootScheduling 及 stream_snapshot.rootScheduling 为 OFF / STARTING / ACTIVE / UNAVAILABLE。请求 ROOT 但未生效时不能把该窗口记为 ROOT 组。结束后还需核对配置恢复及 OFF。

## 多模型批测与性能选项

- pc_bench_start {"mode":"matrix","qualities":[88,90,95,100],"rates":[120,144],"gpuFlush":false,"sampleSeconds":12}
- matrix 仅用于 UDP。省略 modelIds 测全部模型，指定时使用 model_list 返回的 ID 数组。省略 rates 按主屏刷新率选档，最高 240 FPS。JPEG 画质为 70 至 100 的整数。
- 轮询 pc_bench_status 至 running=false，检查 matrix_end.restored 和 failedModels。事件缓冲只保留 96 条，完整结果看 folder 下的 results.jsonl。性能排名不代表识别精度。手机 P95 不含首片到达前的电脑和网络耗时。
- 单画质对照用 throughput 和整数 quality。pc_sender_start 与 pc_bench_start 的 UDP 图像可设 jpegDetail，省略沿用保存值，false 为标准 4:2:0，true 为增强 4:4:0。固定模型、尺寸、画质和帧率，分别记录带宽、掉帧和检测结果。NDI 和校准不传此项。
- 两个工具都接受 gpuFlush 与 gpuBoost，二者独立。gpuBoost 请求 NVIDIA 设备提高时钟，可能增加功耗，只在用户授权后启用。检查发射日志 status=0 并实测收益，不修改全局驱动配置。
- 手机 1.25.0 起，throughput 和 matrix 可在 rootLowLatency=true 时另设 rootFloor，省略沿用手机设置。它会改变前台收流期间共享 CPU 簇的最低频率，需另获授权。检查 root_observed.rootFloorKHz 和退出后的恢复情况。
- 用 captureTrace 和 verifyInput 诊断吞吐。结合 sceneMaxPaintGapUs 和 gapCaptureDeltaUs 分辨窗口绘制、采集或发送停顿。性能测试期间关闭鼠标输出。

## 按键配置与测试边界

- Android 1.27 起，读取 app_status 的 slotCount、editingSlot。只导航到已存在的 key1 至 key5，写入前复核 editingSlot。选择编辑页不会模拟按键，试调期间保持同一页。
- 手机 config_get 和 config_set 的曲线字段为 motionCurve、curveMs、curveSoftness、curveBend。
- 融合验证使用常规收流和手机按键配置。使用临时配置和类别 2 的闭环、松键及稳定性测试不能作为融合验收。


## 单次发射的输入追踪

在授权的本机测试中，向 pc_sender_start 传 {"protocol":"udp","crop":320,"fps":165,"quality":88,"traceInput":true}，从返回值 traceFile 读取本轮 CSV。调用 pc_sender_stop 后立即归档，再开始下一档。后续同路径测试会覆盖。默认关闭。仅追踪开销测量也会影响时延，跨版本比较应保持开关一致。

- input,sequence,hash 标记画面变化。桌面逐行从 (0,0) 起隔点取 BGRA，每行和每列步进 2，忽略 alpha。初值 2166136261，每个 BGR 低 24 位异或后乘 16777619，取低 32 位。未记录新值的序号继承上一帧指纹。32 位可能碰撞，输入集合应先查重，未知指纹排除精度统计并记录。
- 数字行按顺序记录序号、采集、发送开始、发送结束、成功标记、Desktop Duplication 呈现 QPC、累计帧数、入队、复制提交、Map 返回、编码开始、复制调用返回、Flush 返回、Map 开始、Unmap、线程周期。呈现时间是 QPC 原始 tick，其他时刻为单调时钟微秒。结束前预留日志落盘时间，检查序号连续性与区间覆盖。输入诊断不保存画面。
- pc_bench_start 的 verifyInput 是变化计数，与此指纹字段的口径不同。手机端 stream_clock 单次返回不能直接当作两端的时钟偏差。保留双向校时误差及丢帧分母。


### DXJP 首片交付诊断

- 先在同一档位对照 gpuBoost=false 与 true，保持 gpuFlush=false。NVIDIA 设备可按需使用。启用后检查发送日志的 Boost request status=0，不能仅凭 MCP 接受参数判断 GPU 已提频。非 NVIDIA 机器保持默认并自行建立基线。
- pc_sender_start 启用 traceInput 后，在 UDP DXJP 数字行的第 17、18、19 列依次追加首个发送调用成功返回时刻（单调 µs）、JPEG 原始字节数、已尝试的分片数。发送失败时首发返回可能为 0。旧文件和 NDI 仍按 16 列读取。发射完成后计算指纹，CSV 仍在对应数字行之前记录 input 行。诊断默认关闭。
- captureReport 接受完整 16 或 19 列。19 列的成功样本另有 firstSendSamples、firstSendP95Us。后者是第 17 列减第 3 列的 P95，含准备头部的时间，不能理解成网卡出线或到达时间。跨端分析需要手机的内核入栈时间、序号与双端校时。
- 测试与计时边界见 [SM8550 有线实测](SM8550-DXJP-交付与读回.md)。

### 专用 UDP 分片

### 专用 UDP 批量提交与停发计数

在单次 `pc_sender_start` 中传入 `"dxjpBatch":true` 可测试批量提交。只支持专用 UDP，默认关闭。使用 NDI 或 `pc_bench_start` 时省略此项。每次最多提交同一张 JPEG 的 8 个分片，每片仍携带原有的独立帧号、序号和偏移。分片 1400 时，日志应有 `[DXJP] batch=8 segment=1448`。分片 1200 对应 1248。只用 `pc_sender_status.dxjpBatch` 能看到请求值，判断是否持续生效还要排除日志中的 `batch unavailable` 和 `batch retired`。使用 [Windows 的 UDP_SEND_MSG_SIZE](https://learn.microsoft.com/en-us/windows/win32/winsock/ipproto-udp-socket-options)，操作系统可在软件中分段。

在应用返回不支持时按原方式逐片发送。若发送遇到其他错误，当前帧可能不完整，下一帧开始逐片发送。状态不明时重发同一批分片可能造成重复，因此只对系统明确拒绝的整批请求重试。

需要核验漏采时保存 `pc_sender_stop` 响应。仅当 `running=false` 且 `captureCountersFinal=true` 时，`captureCounters` 才是本次会话的停发累计值。第二次停发、强制退出或缺少完整尾行时，不能把缺失计数记为零。运行中读到的是最近一次统计，可能落后约两秒。短测区间与完整会话的边界不相同。队列覆盖 `queueReplaced` 已计入丢帧 `dropped`，累计时只算一次。停发时尚未交给编码器或仍在队列中的任务单列在 `cancelledOnStop`，不计入 `dropped` 或 `queueReplaced`。桌面合并 `dxgiMerged` 只能反映接口交付的桌面更新，不足以独立统计游戏画面漏采。

pc_sender_start 与 pc_bench_start 接受可选整数 dxjpPayload，取 1200 或 1400。只用于 UDP，不传时沿用本机设置，缺省 1200。旧 APP 先用 1200。pc_sender_status 在 UDP 发射期间返回生效值。单次指定不覆盖日常配置。旧客户端若报字段错误，先更新发射器。详见 [兼容与实测](DXJP-兼容与低帧率复测.md)。

仅在获得测试授权后使用。专用 UDP 的 pc_sender_start、pc_bench_start 可传 jpegRestart 布尔值。旧手机端用 false 和 dxjpPayload 1200。新版可对照 true，发射时用 pc_sender_status 检查 jpegRestart。NDI 调用省略该参数。[并行解码实测](DXJP-并行解码.md)

### NDI 单次调度对照

- 先用 tools/list 确认 pc_sender_start 包含 fastWake 和 ndiReadbackPoll。旧版不支持时不要传入这两个字段。
- 基准请求 `{"protocol":"ndi","crop":320,"fps":165,"gpuBoost":true,"gpuFlush":false,"fastWake":false}`。模型边长和帧率依实际设备填写。每轮先停止旧任务，再启动下一轮。
- 首先只改 fastWake 为 true。它请求将采集和发送线程提高到高于普通优先级。省略则沿用进程的 ETHER_FAST_WAKE 环境变量，明确传 false 可禁用。
- 游戏电脑以渲染帧时间为共同指标。先记录相同游戏场景、相同帧率上限下的基线。保持模型、输入顺序、首档帧率及 GPU 设置一致。不要为发射器抢占游戏的高性能核心。
- 其次保持 fastWake 不变，删除 gpuFlush 字段并添加 `"ndiReadbackPoll":true`。仅 NDI 支持，自动提前提交 GPU 工作，轮询预算 500 微秒，之后仍忙就改用阻塞读回。增加电脑 CPU 开销。不要同时显式关闭 gpuFlush。
- 仅当 tools/list 列出 ndiAdaptiveReadback 时，单次发射可传入 {"protocol":"ndi","fps":165,"ndiReadbackPoll":true,"ndiAdaptiveReadback":true}。缺少 ndiReadbackPoll=true、显式禁用 gpuFlush、UDP 或非布尔输入都会拒绝。pc_sender_status 返回本次请求值，不能用它判断具体哪一帧正在轮询。
- 普通使用只需开启 NDI 发射并让手机接收。采集和提交线程启动时优先调度，连接后自动识别主要网络写入线程。设置为 200 FPS 及以下时，还会尝试优先调度同步处理画面的线程。不会要求管理员授权。保持正常使用即可。
- pc_sender_start 的 NDI 参数 ndiAutoWake 默认 true。fastWake 默认随之开启，显式指定 fastWake 优先，ndiCaptureWake 单独指定采集。关闭额外两项识别做对照时请传 {"ndiAutoWake":false,"fastWake":true}。UDP 省略 ndiAutoWake 与 ndiWorkerWake。
- ndiWorkerWake 可独立覆盖。自动模式在 1 至 200 FPS 随 ndiAutoWake 开启。不限帧或高于 200 FPS 默认关闭，避免和游戏抢 CPU。日志 workerWake=1 表示 32 帧周期采样识别并调度成功。此步骤只读取自身进程的线程，无需跟踪权限。
- 返回的 ndiAutoWake 仅表示请求。发射日志 [NDI] autoWake=1 表示已验证写入线程优先级。sampleError=5 表示没有跟踪权限，1168 表示样本不足或发送分散，后者间隔至少 3 秒再尝试一次。请勿因缺少权限反复重启或自动提权。
- 需要手动复核网络写入线程时，可先通过 pc_sender_start 开启 NDI，等手机开始接收、有连续新画面后，单独调用 pc_ndi_io_wake，参数为 {}。只对本次由 MCP 开启的 NDI 发射子进程有效。采样约 650 ms，需要 Windows 跟踪权限，禁止自动申请提权。关闭发射后失效。
- 工具仅统计该进程的大块 Winsock 发送入口事件，不保存内容。某一线程至少 32 条且占比达到 80% 才尝试将其从普通调至高于普通一级。ok、pid、tid、eventSharePct、changed 分别表示核验结果、进程、线程、事件占比和是否发生改变。重复调用可能返回 changed=false。权限不足、无流量、线程不明确时保留原调度。遇到错误不要循环重试，继续正常发射。比较时保持 fastWake、采集尺寸、帧率和负载一致。
- 测试 NDI 采集调度时，给 pc_sender_start 传 {"protocol":"ndi","fps":240,"crop":320,"fastWake":false,"ndiCaptureWake":true,"traceInput":true}。ndiCaptureWake 只请求提高采集线程的 CPU 优先级，默认关闭，不能和 fastWake 同开。要同时提高采集与编码线程优先级，只开 fastWake。通过 pc_sender_status 核对请求，再查子进程日志 [Wake] capture=1。不要用请求值代替系统实际结果。
- NDI 开启输入跟踪后，停流时保存同一轮的提交记录、配置文件名后缀 .cadence.csv 和 .lifecycle.csv。后者记录 AcquireNextFrame、队列锁和 ReleaseFrame，单位微秒，present 列使用 QPC tick。hr 非零且 release 为零表示获取失败，等待超时不会调用 ReleaseFrame。仅做性能排查时开启跟踪。
- 测试 NDI 带宽时可用 pc_sender_start 参数 {"protocol":"ndi","crop":320,"fps":240,"ndiPair":true,"ndiCadence":true,"gpuFlush":true,"ndiReadbackPoll":true,"ndiAdaptiveReadback":true,"traceInput":true}。ndiPair 默认关闭，仅接受布尔值。紧密排列且行宽符合条件时自动选择 AVX2，日志 pair filter=4 avx2=1 表示支持宽向量。其他情况保留原实现。它把横向相邻像素的颜色稍微拉近，每个颜色分量最多变化 4 级，会改变检测输入。不能同时打开 ndiFilter。先以同样的图像顺序关闭 ndiPair 做基准，对照检测结果、发射 CPU 和含掉帧的最差窗口。pc_sender_status 的 ndiPair 应与请求一致。原始输入指纹在滤波前计算，不能证明处理后的图像完全相同。
- 排查采集间断时只切换 fastWake。它会请求提高采集与编码线程的 CPU 优先级，需核对日志中的 [Wake] capture=1 和 [Wake] encode=1。独立记录模拟游戏实际帧率和 DXGI 合并次数。
- 排查高刷新率发射不足时，给 pc_sender_start 传入 {"protocol":"ndi","fps":240,"ndiCopyQueue":true,"ndiCopyOverlap":true,"ndiCadence":true,"traceInput":true}，另按原配置填写源名和尺寸。ndiCadence 默认关闭，仅用于 NDI。显示器刷新率不超过目标 FPS 时，允许新画面最多提前一帧周期通过限帧。其余情况最多提前四分之一帧周期，下一帧仍按原时间表计算，不重复发送旧画面。对照时只切换 ndiCadence。开启输入跟踪后，请在停流后保存配置路径后缀为 .cadence.csv 的文件，再开始下一轮。该表记录有呈现时间的采集、合并更新及主动跳过情况。

- 试验复制与采集重叠时，传入 {"protocol":"ndi","fps":165,"ndiCopyQueue":true,"ndiCopyOverlap":true}。这让发送线程等待读回结束，采集线程可提前请求下一帧。仅一条 GPU 复制在途，复用纹理前仍要等栅栏。默认关闭。不改变 NDI 同步发送方式。先确认日志有 COPY verified overlap=1，且未出现 fallback D3D11。对照时只切换最后一个参数。
- 只对 NDI 试用独立 GPU 复制队列。先查 tools/list，再给 pc_sender_start 传入 {"protocol":"ndi","fps":165,"ndiCopyQueue":true}。默认关闭。pc_sender_status 的 ndiCopyQueue 仅表示请求。检查 log 中有 [NDI] COPY verified 且无 fallback D3D11。带黑边的帧使用常规读回。功能不可用时保持常规路径。GPU 轮询和预取仅对常规路径生效。比较时保持手机设置不变，同时记录游戏帧时间、实际送达率、丢帧和输入一致性。
- 需要对照图像复制开销时，先在 tools/list 确认支持 ndiReadbackPrefetch。传入 {"protocol":"ndi","fps":165,"ndiReadbackPrefetch":true} 可为完整裁剪区提前读取后续缓存行，不改变输入像素。默认关闭，独立于轮询选项。带黑边仍沿用原复制方式。UDP 和非布尔输入会拒绝。pc_sender_status 显示当次请求。保持手机查询模式不变，按关闭、开启、开启、关闭的顺序对照，没有收益就保持关闭。
- 自适应读回默认关闭。开启后，500 微秒内未能读回会增加失败计数，命中则减一，最低为零。计数到 4 后改为阻塞等待。每 16 帧重新探测，探测成功或连续 3 次阻塞读回低于 350 微秒后恢复。停发重启会重置。以游戏帧时间、发送帧数、掉帧和手机出结果时间一起判断，单看 CPU 占用会误判。
- pc_sender_start 和运行中的 pc_sender_status 回显本轮请求。查看返回的 log 文件，核对 [Wake] capture=1、[Wake] encode=1 以及 [NDI] readback poll=500us。回显值本身无法证明操作系统接受了请求。
- 开关只影响本次 MCP 发射。对比相同素材、刷新率下的实发帧率、覆盖数、含掉帧 P95 和最差五秒窗口。优先用反序复测排除顺序影响。

### 移动鼠标时发射帧率下降

[高刷桌面采集操作](高刷桌面采集.md)。pc_sender_start 的 captureMode 为整数，0 常规 DXGI，1 Windows 图形捕获，适用于专用 UDP 和 NDI。pc_sender_status 仅回显请求，运行日志出现 WGC cursor=off 且无 switching to DXGI 才能按无光标路径统计。无光标捕获可能显示系统边框。dxjpCopyOverlap 与 dxjpCadence 仅支持 UDP，类型为布尔值。NDI 继续用 ndiCopyQueue、ndiCopyOverlap 和 ndiCadence。各次 MCP 启动都需明确传入本轮参数，不自动写回 GUI 配置。

### NDI 手机色彩与亮度

[可复测的参数组](NDI-手机画质与延迟.md)。pc_sender_start 的 ndiTexture 是整数。0 保留 BGRX，1 转 UYVY，2 转 UYVY 并限制局部亮度变化。默认 0。仅在 NDI 模式传入。1 和 2 需要 AVX2、边长为 16 的倍数且不超过 576，不可同时启用 ndiPair 或 ndiFilter。查询 pc_sender_status，核对日志及手机实际收到的尺寸，再采样。源图指纹记录转换前的画面。对照检测必须比较同图的手机输出。

### NDI 带宽对照

仅当用户允许改变传输图像时，在 pc_sender_start 中设置 `"ndiFilter":true`。缺省关闭，每次发射重新指定。不要在 UDP 中传此字段。运行时用 pc_sender_status 检查 ndiFilter，停流后配置不保留。

该选项使用水平三点滤波降低纹理细节，每个 B、G、R 分量变化最多 4 级。图像尺寸不变。它可能影响细小目标和检测结果，也会增加电脑处理量。先按相同画面和刷新率做开关对照，比较手机带宽、掉帧、P95 和检测精度。只有带宽或延迟确有改善且精度可接受时再使用。traceInput 记录滤波前的素材指纹，统计时把编码线程取帧到调用 SDK 的时间也算入总耗时。

### 交付等待与覆盖核对

SM8550 有线 320×320 实测，165 FPS 高纹理样本中，只允许电脑测试进程使用性能核未改善等待。保持现有调度。对比时应检查 pc_sender_status 中的实际参数，记录 traceInput，确认使用同一组图片。相邻画面相同时指纹省略，只有帧号连续才可沿用。同步 SDK 调用与实际交付有重叠，不将两段相加。

手机 1.28.0 (64) 开始支持在测量开始和结束时核对覆盖。两次均须在同次收流期间查询 app_status，第二次在停流前。stream.ndiDelivery 中 sessionNs 必须一致。recentOverwrites 返回最近 32 组序号和手机交帧间隔。按 ordinal 去重，只核对已编号的流。超过 32 条的缺失记录不能靠累计数还原。分析脚本见手机工程 tools/ndi_flow.py 和 tools/ndi_scenes.py。

## DXGI 无图通知核对

仅在授权测试时给 NDI 发射设置 `traceInput=true`。停流后、下轮启动前，成对保存配置旁的 `.pointer.csv` 和 `.lifecycle.csv`。前者只记录成功的 Acquire，后者还包含失败或超时。按 acquired（主机单调时钟微秒）逐条对齐。present 和 mouse 使用原始 QPC tick，换算需读取本机频率。present=0 且 mouse 非零表示仅收到指针更新，不能算作图像丢失。shapeBytes 表示形状数据长度，visible=-1 表示本次没有可用的指针可见性。没有坐标和形状内容。仅测试时开启，日常关闭以减少写盘。

## 主动共享画面（仅限明确支持的源程序）

普通窗口用 captureMode=3。仅当源端已启用 LanStream 主动共享 v2 且用户同意时，才用 pc_sender_start 的 captureMode=4。填当前可见顶层窗口的十进制 captureWindow、所属 capturePid，crop 须等于源程序发布边长及模型输入。先停旧发射，启动后核对 pc_sender_status 和实际收帧。失败时保持停发，检查同一显卡、唯一读端、源窗口是否可见及共享状态。禁止自动改采整个桌面。结束先调用 pc_sender_stop，再关闭源程序。

## 专用 UDP 读回对照 · signed107

仅在用户另行授权发射对照后使用。沿用用户已确认的目标、端口、帧率、画质和裁剪。在 pc_sender_start 中设 protocol 为 udp、captureMode 为 0。先将 dxjpMappedReadback 和 dxjpCopyOverlap 均设为 false。下一轮只将前者改为 true 测映射读回，第三轮只将后者设为 true 测独立复制。两者互斥，均为布尔值。切换前先 pc_sender_stop 并核对已停。NDI 请求省略这两个字段。

核对 pc_sender_status、实际运行日志和漏采量。只在取得同一源画面的上传时间及手机时钟校准数据时报告源图全链路。对比游戏渲染帧率、发送端 CPU 和检测完成率。没有一致收益就保留常规读回。

## GPU 事件等待对照 · signed108

仅在用户授权的专用 UDP 对照中使用。保持同一采集对象和设置，用 pc_sender_start 设 gpuFlush=true、dxjpCopyOverlap=false、dxjpMappedReadback=false。第一轮 dxjpGpuEvent=false，第二轮改为 true，停止后交换顺序再测。每轮先用 pc_sender_stop 停发并核实空闲。目标帧率、质量、模型和发射目标沿用用户配置。

- captureMode=0 采集桌面，1 采集无光标桌面，3 只采指定窗口。模式 3 同时传当前 captureWindow 和 capturePid。窗口变化必须重查句柄和进程，不得自动扩大采集范围。
- dxjpGpuEvent 为布尔值。开启会请求提前提交。不要显式关闭 gpuFlush，不与独立复制或共享模式组合。NDI 省略 dxjpGpuEvent 字段。
- pc_sender_status 显示请求值。日志的 readback event enabled 表示初始化成功。如果出现 retired 或 unavailable，请记录回退。比较 CPU、渲染帧时间、唯一新图和包含缺帧的源图延迟，禁止将重复输入算成新图。没有源程序时间标记时只能报告取图后数据。

## 检查限帧前到图量 · signed115

请求 pc_sender_status。桌面 DXGI 的 captureRate 与累计 captureCounters 分开读取。前者覆盖最近一到两次约 2 秒的统计，spanMs 是时间跨度，beforeThrottleFps 是每秒到达的图像间隔数。只更新指针的通知不计入。静止、样本不足、极低帧率或限帧关闭时字段可能缺失，不要补零。

- observing 表示继续观察。
- inputLimited 表示连续两个区间取图和发送均不足。画面确实持续变化时，可让用户试 tryFps 给出的档位。它不改变当前配置。
- outputLimited 表示取图量接近目标，发出量偏低。先查 throttled、queueReplaced 和编码耗时。

两段发出量分别低于目标 99%、合计低于 97.5% 时才判断持续不足。该统计不能直接推导源程序漏帧数或手机丢包。dxjpCadence 开启且 DXGI 专用 UDP 档位低于当前屏幕刷新率时，节奏控制按真实到图累积，最多保存六次机会。每张新图只允许发一次。

## DXGI 归还时机与 GPU 栅栏 · signed113

`pc_sender_start` 增加两个独立的实验开关，默认均关闭。只在用户允许发送桌面中心区域时使用。下方是必须合并到已配置好手机地址、端口和尺寸的 UDP 请求中的选项。

```json
{"protocol":"udp","captureMode":0,"gpuFlush":true,"dxjpGpuEvent":true,"dxjpMappedReadback":false,"dxjpCopyOverlap":false,"dxgiEarlyRelease":false,"dxgiFence":false}
```

- `dxgiEarlyRelease` 在发射器提交中心区域的拷贝后立即归还系统帧，随后只读自己的缓冲区。开启后若归还失败会停发。关闭再重试。
- `dxgiFence` 为每次拷贝指定一个递增的 GPU 完成序号。关闭时使用原有的 GPU 事件等待。栅栏不可用、通知失败或超时会退回常规 Map，仍须映射成功才能编码。
- 只能传布尔值。NDI 请求应省略两项。启用任何一项都要求 GPU 事件开启、常规桌面 DXGI、独立复制和映射读回关闭。两项互不依赖。
- 先测双关，再分别单开和双开，反序再测一轮。对比不同画面数、源图至结果延迟和渲染帧率。不能直接比较两种模式中 ReleaseFrame 至下一次调用的时长。
- `pc_sender_status` 回显请求。逐轮查看新进程日志 `[DXGI] fence=0 earlyRelease=0`，核对对应的 0 / 1 和 `[GPU] readback event enabled`。有 unavailable、retired、未匹配日志时，单独标注降级。将两项设为 false 并恢复原 GPU 事件开关后重启即可退出对照。

## DXGI 调度实验 · signed112

仅在用户已授权发送桌面中心区域时使用。日常保留默认值。把以下字段并入 `pc_sender_start` 的合法请求，先跑基线，两项都关闭。每轮先停发，再分别只开第一项、只开第二项、两项都开。前后都测一遍停发的渲染帧率。

```json
{"protocol":"udp","captureMode":0,"fastWake":false,"gpuBoost":false,"dxjpCopyOverlap":false,"dxgiPerfCores":false,"dxgiGpuYield":false}
```

- `dxgiPerfCores` 仅为采集线程申请 Windows 报告的最高性能等级 CPU 集合。使用已选核心、核心性能等级相同、多个处理器组或不足两个可用性能物理核心时保留原调度。与 `fastWake` 互斥。
- `dxgiGpuYield` 只请求把采集设备 GPU 相对优先级调到 −1。与 `gpuBoost` 及环境变量 `ETHER_GPU_PRIORITY` 互斥。
- 两项均为布尔值。NDI 不接受这些参数。启用时要求专用 UDP、DXGI 桌面、关闭独立复制。无需 ROOT，不会改游戏或系统全局优先级。
- `pc_sender_status` 回显请求。分别查发射日志 `[DXGI] perfCores=1` 和 `[DXGI] gpuYield=1 priority=-1`。如出现 0、缺日志或进程重启后未重新确认，不能将该组算作开关生效。采集失败时先停止，再恢复基线。不要偷偷换成其他取图范围。

## WGC 帧池对照 · signed110

在用户明确授权采集后，用 `pc_sender_start` 的 `captureMode=3` 和实时核对的 `captureWindow`、`capturePid` 选中指定窗口。布尔参数 `wgcCropPool` 默认 false，设 true 可缩小窗口帧池。保持协议、裁剪尺寸、帧率、画质及读回开关相同。每轮查看 `pc_sender_status` 返回的窗口和开关，检查实际图像。切换前先用 `pc_sender_stop` 停发。窗口失效时停止，禁止擅自改为桌面。仅凭状态值无法证明提速或图像更新。

仅在用户允许发送桌面中心时，才可用 `captureMode=1` 测试 WGC 无光标桌面。不要传入窗口句柄或进程号。先用 `wgcCropPool=false`，停发后设为 true 复测。缩小帧池不会缩小授权范围。若失败，告知用户原因，关闭该项并保持原采集范围。不要用桌面模式替代用户指定的窗口。DXGI 和主动共享模式不支持开启此项。

判断独立翻转要检查源程序呈现事件。判断重复和漏采要匹配实际画面与源图编号。没有源端时间和配对依据时，仅报告可测区间，不得把取图后延迟当作源图到检测的全链路延迟。

## 专用 UDP 高刷计时 · signed118

仅在用户允许发送屏幕中心后使用。保持已核对的目标、端口、裁剪、画质和目标帧率。下列为合并到 \`pc_sender_start\` 的采集字段。

\`\`\`json
{"protocol":"udp","captureMode":0,"dxgiFineTimer":true,"dxjpGpuEvent":true,"gpuFlush":true,"dxjpCadence":true,"dxjpCopyOverlap":false,"dxjpMappedReadback":false,"gpuBoost":false}
\`\`\`

先设 \`dxgiFineTimer=false\` 做常规对照，停发并确认空闲后只改为 true。屏幕和目标都达到 165 时才请求 0.5 ms 计时。\`pc_sender_status\` 显示请求，运行日志中的 \`fineTimer=1 eligible=1 requested100ns=5000\` 表明本次计时请求成功。低于门槛或系统不支持时沿用常规计时。不要给 NDI 传 dxgiFineTimer，也不要同时启用 WGC、指定窗口或独立复制。若需验证 NVIDIA Boost，单独改变 \`gpuBoost\` 并核对日志。每组确认停发和退出成功。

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

pc_sender_start 与 pc_bench_start 接受可选整数 dxjpPayload，取 1200 或 1400。只用于 UDP，不传时沿用本机设置，缺省 1200。旧 APP 先用 1200。pc_sender_status 在 UDP 发射期间返回生效值。单次指定不覆盖日常配置。旧客户端若报字段错误，先更新发射器。详见 [兼容与实测](DXJP-兼容与低帧率复测.md)。

仅在获得测试授权后使用。专用 UDP 的 pc_sender_start、pc_bench_start 可传 jpegRestart 布尔值。旧手机端用 false 和 dxjpPayload 1200。新版可对照 true，发射时用 pc_sender_status 检查 jpegRestart。NDI 调用省略该参数。[并行解码实测](DXJP-并行解码.md)

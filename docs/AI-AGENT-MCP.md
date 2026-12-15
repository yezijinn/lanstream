请帮我在当前 AI 客户端配置 LanStream 桌面 MCP。手机负责日常主控，电脑负责发画面和经我授权的联调。
1. 在当前客户端查找用户级 MCP 设置，保留现有服务器。新增或更新名为 lanstream 的 HTTP MCP 服务，地址 {{URL}} 。这是本机回环地址，服务路径必须保留 /mcp。不要把 HTTP 端点当作 stdio 命令。
2. 若桌面服务设置了令牌，用客户端的安全凭据功能提供 Authorization 的 Bearer 令牌。不要输出令牌、上传配置或把手机 Token 当作桌面 Token。不要擅自开放防火墙或改变监听范围。
3. 服务未启动时提示我在「自动化」页点「启动服务」。使用客户端原生 MCP 初始化并刷新 tools/list，先只调用 pc_status、pc_sender_status、pc_bench_status。若手机已连接，再用 pc_phone_call，参数 {"name":"app_status","arguments":{}}。需要连接手机时调用 pc_phone_connect，host 必须填手机实际 IPv4，port 填手机 MCP 网关端口。缺少地址时请询问我。报告工具可用性、手机版本、连接和当前任务。客户端不支持 HTTP 时说明缺失能力，未经允许不要安装软件。
4. 配置结束即停。未获我明确授权，不启动采集、发射、调参、ROOT 或鼠标测试，不更改手机设置。不要假定电脑是 165 Hz 或模型固定为 320。
5. 若之后我明确要求性能评估，先确认手机前台、选好模型、已停流、鼠标输出关闭、图片已配置。调用 pc_bench_start，参数 {"mode":"assess","seconds":300,"qualityFloor":80,"compareRoot":false}。手机已有 ROOT 开关也会影响评估，先核对。画质最低 70，所有测试不超过 240 FPS。轮询 pc_bench_status 到结束，必要时 pc_bench_stop 并检查恢复。分别报告目标、实发、完成、P95、掉帧和建议。达到上限只写「通过 240 FPS」，不要推断更高值。


## 1.24.0 · NDI® 与专用 UDP

[NDI 官网](https://ndi.video/) · NDI® is a registered trademark of Vizrt NDI AB.

- 手机负责日常主控。确认用户允许局域网发布后，pc_sender_start 可传 {"protocol":"ndi","crop":320,"fps":165}。crop 应为当前模型边长，未提供时从手机读。NDI 源为 LanStream。pc_sender_status 检查协议和进程。pc_sender_stop 只停止由 MCP 启动的发射。
- 手机端 ndi_sources 返回局域网完整名称。用 stream_start 传 {"protocol":"ndi","source":"实际完整名称"}。等待 stream_snapshot 有新鲜且尺寸匹配的图像后再调用 inference_start。stream_stop 同时停止推理和接收。选 UDP 时恢复端口和质量设置，NDI 不使用 JPEG 质量参数。
- 1.25.0 的 NDI 自动批测使用临时源 LanStream-test-数字，只连接本组同名来源，避免同网段串流。手动发射和 pc_sender_start 仍使用 LanStream。
- 自动测试示例 pc_bench_start 传 {"mode":"throughput","protocol":"ndi","rates":[120,144,165,200,240],"sampleSeconds":60}。比较协议时单独再跑 protocol=udp。pc_bench_status 等 running=false，再检查 passed 和各窗口。NDI 仅支持 throughput 和 modes。throughput 可以缩短采样时长，短测不代表热稳定。MCP 只报告手机阶段耗时，跨机绝对延迟需另外校时和记录序号。同名测试源不唯一时自动中止。

## 1.24.3 ROOT 吞吐对照

- 在用户明确授权的测试中，pc_bench_start 可发送 `{"mode":"throughput","protocol":"ndi","rates":[165],"sampleSeconds":30,"rootLowLatency":true}`。UDP 可将 protocol 改为 udp。省略 rootLowLatency 仍使用系统调度。其他模式不可传此参数。测试前检查手机前台、输出关闭、未收流、目标图已配置且无同名源。
- 轮询 pc_bench_status，检查 root_observed 事件、passed、restored 或 completed。手机 app_status.stream.rootScheduling 及 stream_snapshot.rootScheduling 为 OFF / STARTING / ACTIVE / UNAVAILABLE。请求 ROOT 但未生效时不能把该窗口记为 ROOT 组。结束后还需核对配置恢复及 OFF。
- NDI 首帧超时会重启本次测试创建的 sender 并重新搜索同名来源，最多重试两次。出现 sender_retry、ndi_retry 时取最后一次发射日志，并核对序号与手机时间。NDI 不会应用 JPEG 增量解码。双网卡环境以实际接口计数验证路径。tools/tests/compare_streams.py 可用 AIM_BENCH_ROOT=1 启用本次 ROOT 对照。

## Matrix / GPU
- pc_bench_start {"mode":"matrix","qualities":[88,90,95,100],"rates":[120,144],"gpuFlush":false,"sampleSeconds":12}
- UDP only. Omit modelIds to test the full phone library, or supply an array of model_list IDs. Omit rates for automatic primary display Hz up to 240. JPEG integers 70..100. Set rootLowLatency only with permission.
- Poll pc_bench_status until running=false. Check matrix_end.restored and failedModels. Read results.jsonl in folder for complete rows (96-event buffer). Rank performance only. No ground truth. Phone P95 excludes PC/network before first fragment.
- pc_sender_start / pc_bench_start accept gpuFlush boolean. Use mode throughput with quality integer for single JPEG tests. NDI ignores JPEG.

## 1.25.0 capture and performance options
- pc_sender_start / pc_bench_start: gpuBoost (boolean) is an optional NVIDIA device clock request. Independent of gpuFlush. Check sender log for status=0 and verify measured performance. Higher power. Use only with approval. No global driver profile writes.
- pc_bench_start {"mode":"throughput","protocol":"ndi","rates":[120,144,165],"sampleSeconds":60,"gpuBoost":true,"gpuFlush":false,"rootLowLatency":true,"rootFloor":true}
- rootFloor is optional for throughput/matrix with rootLowLatency=true. Omit to follow phone setting. Changes shared CPU cluster minimum while foreground streaming. Only with explicit user permission. Verify root_observed.rootFloorKHz and restoration. JPEG applies only to UDP. Require phone 1.25.0 for rootFloor.
- Phone config_get/config_set: motionCurve, curveMs, curveSoftness, curveBend. Never enable mouse output for performance tests.

For pc_sender_start and pc_bench_start with UDP images, jpegDetail is optional and boolean. Omit it to use the saved setting. False uses 4:2:0 and true uses 4:4:0. Compare both at equal quality, model, crop and FPS. Record bandwidth, drops and detections separately. Do not pass it for NDI or calibration.

Android 1.27+ edits one binding at a time. Read app_status.slotCount and editingSlot, navigate to key1..key5 only when the slot exists, and verify editingSlot before any per-key edit. Navigation does not simulate a press. Keep the editor unchanged until a trial has completed. Use captureTrace and verifyInput for throughput diagnostics. Use sceneMaxPaintGapUs and gapCaptureDeltaUs to distinguish a slow test window from a slow capture or send.

Fusion validation requires ordinary streaming and a phone profile. Bench, release and stability trials override profiles and use category 2. Do not report their results as head/body fusion tests.

# NDI 手机发射的画质和延迟选项

适用版本为 LanStream 内测 signed83。普通 NDI 仍按原方式发射。专用 UDP 的 JPEG 画质、分片和并行解码不受影响。

## 选择方法

先停止发射。在发射器实际使用的配置文件 [Sender] 下只保留一条 ndi_texture 设置，保存后重启发射。用 MCP 时改用下表右列，每次启动带上该参数。普通 NDI 和自动化发射使用不同配置文件。

|需要什么|INI|pc_sender_start|
|---|---|---|
|原有图像路径，或电脑不满足条件|ndi_texture=0|ndiTexture 为 0 或省略|
|优先保留细节，先试这一档|ndi_texture=1|ndiTexture 为 1|
|高纹理画面优先降低交付耗时，允许轻微平滑|ndi_texture=2|ndiTexture 为 2|

- 1 和 2 都要求电脑支持 AVX2，裁剪边长是 16 的倍数且不超过 576，收发两端尺寸与模型一致。原图 BGRX 先在电脑转换为 UYVY 4:2:2。选 2 时，额外将每个 2×2 块的亮度往平均值移动，单个 Y 值最多改变 8 级。这个限制只针对转换后的亮度，不能当作 RGB 或 NDI 解码后的误差上限。
- 不与 ndi_filter、ndi_pair 同时开启。手改 INI 时，旧滤镜优先，不满足转换条件则沿用原路径。MCP 对不支持的参数组合直接报错。启动日志中出现 UYVY BT601 texture=1 或 2，才表示转换已启用。停流后恢复 0 即可退回原路径。
- 只想降低 CPU 占用时，也可单独比较独立复制队列。它会把等待移到发送线程。核对日志中的 COPY verified overlap=1 和是否出现 fallback D3D11。用相同游戏画面同时比较游戏帧率、掉帧及手机检测耗时，不能只看发射器的采集耗时。

## MCP 对照

在手机已选 320 INT8 模型、接收端准备好且允许发布局域网画面后，用 pc_sender_start 调用下列参数。手机选择对应的 LanStream 源接收。用 pc_sender_status 核对启动请求，用 pc_sender_stop 停发。每次只改 ndiTexture，分别测 0、1、2。常规使用不需要打开 traceInput。

```json
{"protocol":"ndi","crop":320,"fps":240,"ndiTexture":2,"gpuBoost":false,"gpuFlush":true,"ndiCopyQueue":true,"ndiCopyOverlap":true,"ndiReadbackPoll":true,"ndiAdaptiveReadback":true,"ndiCadence":true}
```

内部实现位于 src/sender/ndi_uyvy.h。发送线程预分配每像素 2 字节的缓冲区，按两行一组处理，复用到下一次同步 SDK 调用。颜色转换、横向色度采样与可选亮度调整在一次遍历中完成。320×320 每次向 SDK 提交 204800 字节，原输入 409600 字节。GPU 仍读回原始 BGRA，线上字节量取决于 NDI 压缩。没有改变协议、模型、接收端或桌面截图功能。

单元验证使用 tests/ndi_uyvy_test.cpp。对比独立整数参考实现，覆盖行填充、非对齐起点、跨行边界、输出哨兵及两种变换。实测只覆盖指定设备与训练集，其他游戏和模型请复测小目标。

# LanStream

开发和构建说明见 [开发与构建](docs/开发与构建.md)。

局域网低延迟画面传输工具。
单文件桌面端，发送端与接收端共用同一个程序。
面向 640×640 中心裁剪画面，适合喂给本机 AI 推理。

## 下载

- Gitee：<https://gitee.com/yezijinn/lanstream/releases/tag/20261205>
- GitHub：<https://github.com/yezijinn/lanstream/releases/tag/20261205>

下载 `LanStream.exe` 后直接运行，无需安装。
压缩包内的 `SHA256SUMS.txt` 可用于校验。

## 两种传输

| 模式 | 需要 Npcap | 需要管理员 | 适用 |
|---|---|---|---|
| UDP | 否 | 否 | WiFi、路由器、跨网段 |
| ETHER | 是 | 是 | 网线直连、巨型帧 |

UDP 优先保证易用；ETHER 优先保证直连性能。
首次运行按向导选择同一种连接方式。UDP 可以混用 Wi‑Fi 和有线网卡，通常保留自动选卡即可。

## 首次使用

1. 运行 `LanStream.exe`。
2. 选择“发射端”或“接收端”。
3. 选择连接方式：网线直连选 ETHER，WiFi/路由器选 UDP。
4. 按向导选择网卡、填写对端信息。
5. 先启动接收端，再启动发射端。

UDP 模式不需要 Npcap，也不需要管理员权限。
ETHER 模式需要安装 Npcap，并以管理员身份运行。

### Npcap

Npcap 是第三方组件，本项目不随包分发。
官方下载：<https://npcap.com/dist/npcap-1.88.exe>

Npcap 许可证禁止未经授权再分发安装包。
因此 Gitee/GitHub 只提供程序本体，不提供 Npcap 镜像。
安装时保留默认选项即可。

## 网络设置

- 两端需在同一网段，或路由可达。
- UDP 监听端口默认 `4456`，两端必须一致。
- 防火墙需放行对应 UDP 端口。
- 巨型帧需交换机/网卡端到端开启，MTU 通常为 9000。
- UDP 普通网络建议将 `max_payload` 设为 `1200`，ETHER 普通直连可用 `1400`。开启端到端巨型帧后可用 `8000`。
- ETHER 直连时填写对端 MAC；UDP 时填写对端 IP。

## 画面与配置

- 只发送屏幕中心裁剪区域，默认 640×640。
- 裁剪尺寸范围 16–4096。两台电脑都使用各自配置的 [Sender] crop，设置值应一致。
- 目标帧率默认 240，范围 0–1000。
- JPEG 质量默认 100，范围 1–100。
- 源画面小于裁剪尺寸时，居中黑边补足，保持输出尺寸稳定。

配置文件默认在程序同目录的 `config.ini`。
没有配置文件时，程序会进入首次向导。
也可用 `--config "完整路径"` 指定配置。
路径含中文或空格时，必须加引号。

示例配置见 `config.example.ini`。

## 后台截图

在「截图」页填写本机保存目录与间隔。按需开启「发射时保存」或「接收时保存」，再点「保存截图设置」。发射保存编码前的裁剪画面，接收保存解码后的画面。目录留空时，使用配置文件旁的「截图」文件夹。

「开始独立截图」只采集主显示器的 SDR 桌面。PNG 保留 Windows 提供的 8 位 RGB 像素和原始尺寸。可选择仅在有新鼠标或键盘活动时保存。间隔同时作为最短保存周期，截图在窗口最小化后仍可运行。

## 发给手机 APP

1. 让电脑和手机接入可互通的局域网。在手机 APP 的推理页查看「本机 IP」和端口。端口是 APP 监听 UDP 的编号，通常为 12345，以界面为准。
2. 在手机选择「专用 UDP」或「OBS UDP」，点击「启动模型推理」。
3. LanStream 设为发送端，在运行页的「发射模式」选与手机对应的按钮，填写手机 IPv4、端口、正方形裁剪尺寸、JPEG 画质和帧率，再点「开始」。应用自动保存并按协议分包。
4. 两种都支持时优先选「专用 UDP（DXJP）」。首次测试可用 416×416、画质 95、30 FPS；有稳定画面后再试 60 或 120 FPS。OBS UDP 自动发送 1024 字节定长数据报，并用零补齐末包。

## 发给支持 NDI 的电脑软件

安装 [NDI 6 Runtime](https://ndi.link/NDIRedistV6) 后，在发送端「运行 → 发射模式」选择「NDI」。设置裁剪尺寸和目标帧率，点击「开始」。接收软件刷新 NDI 源列表后，选择发送电脑下的「LanStream」。该模式发送 NDI High Bandwidth 视频，实际帧率受采集、网络和接收软件影响。[NDI 官方网站](https://ndi.video/)

Windows 上的 LanStream 会查找 NDI 官方安装注册的位置和默认安装目录。刚安装 Runtime 时，可以直接从原来的 LanStream 窗口重试。若日志提示「无法加载」并附 Windows 错误码，请用官方 x64 安装包修复后重试。

接收端安装 Runtime 后，在「运行」页点「NDI 接收 → 搜索 NDI 源」。通过「上一个」「下一个源」选中来源，再选转发格式。同机接收填 `127.0.0.1`，端口填目标软件的监听端口。针对原神的 OBS 网络输入选「OBS UDP 转发」，常规 UDP 选项发送 LanStream 的 LSTR 分片。两端裁剪尺寸按接收软件需要设置。

## 发给支持 OBS UDP 的电脑软件

直连时，发送端在运行页选择「OBS UDP」，目标填接收电脑 IPv4，端口填接收软件的监听端口。接收电脑只需开启接收软件的 OBS 网络输入。

使用「常规」UDP 或 ETHER 时，在副机启动 LanStream 接收端，将重组后的 JPEG 以 OBS UDP 转发给本机接收软件。副机配置的 `[Receiver]` 设置 `udp_forward_ip=127.0.0.1`、`udp_forward_port=12345`、`udp_forward_format=obs`。常规 UDP 的发送目标端口和副机 LanStream 的 `listen_port` 均可用 `12346`，接收软件继续监听 `12345`。两端的 `[Sender] crop` 保持一致。ETHER 模式需选两端直连网卡，发送端填写副机直连网卡 MAC。OBS UDP 转发按固定 1024 字节发送，末包补零。

## 给 AI 读取画面

接收端把最新帧写入本机共享内存。
共享内存名：`Local\LanStreamFrame_v1`
就绪事件名：`Local\LanStreamFrameReady_v1`

三槽轮换，只保留最新帧。
每帧为 BGRA，宽高与裁剪尺寸一致。
读取示例见 `src/tools/shm_read_example.cpp`。

消费者应以 `write_index` 变化判断新帧。
不要依赖帧序号单调，UDP/ETHER 双路时序号可能交错。

## 界面

- 仅暗色主题。
- 界面操作通过按钮完成。输入框支持中文和标准文本编辑。
- 运行页显示连接、预览、帧率与分段耗时。
- 诊断页给出检查项、原因与下一步。
- 设置页保存配置；引擎运行时会阻止保存，避免配置不一致。

## 性能

2.5G 直连、640×640、JPEG q80 的实测结果：

- 发送约 240 fps，接收约 235–240 fps。
- 接收端 0 解码失败、0 丢弃。
- 采集到共享内存平均约 1.9–2.0 ms。
- 1G 链路平均约 1.9–2.0 ms。
- 具体数值随硬件、桌面内容与驱动变化。

延迟不含 GUI 预览与 AI 推理。
GUI 预览按 30 fps 刷新，不阻塞传输。

## 常见问题

**启动后收不到画面**
先确认接收端已启动，再启动发射端。
UDP 检查端口与防火墙；ETHER 检查 MAC、网卡与管理员权限。

**提示需要 Npcap**
ETHER 模式需要 Npcap。
安装官方 Npcap 后重启程序；只用 UDP 可跳过。

**提示管理员权限**
ETHER 需要访问网卡驱动。
右键程序，选择“以管理员身份运行”。

**画面静止时帧率很低**
DXGI 只复制桌面新帧。
桌面不动时帧率下降是正常现象，不是编码或发送变慢。

**中文路径打不开**
给 `--config` 的路径加引号。
例如：`--config "D:\测试 目录\配置.ini"`

更多故障排查见 `README` 下方与诊断页。

## 安全与误报

程序不注入进程、不挂钩、不写启动项、不下载执行代码。
程序只做屏幕采集、JPEG 编码、网络发送、共享内存写入。
发布文件未签名，首次运行可能触发 SmartScreen 提示。
安全说明与误报处理见 `docs/SECURITY.md`。

## 构建

需要 Visual Studio 2022 C++ 工具链与 Windows SDK。

```bat
python scripts\build.py
```

或：

```powershell
powershell -ExecutionPolicy Bypass -File scripts\build.ps1
```

脚本会生成单文件 `dist\LanStream.exe` 并更新 SHA256。

可选提交前检查：

```powershell
powershell -ExecutionPolicy Bypass -File scripts\install-hooks.ps1
```

钩子会检查旧产品名残留、空白错误，并编译单 exe。

源码目录：

- `src/gui`：桌面端。
- `src/sender`：采集、编码、发送。
- `src/receiver`：接收、解码、共享内存。
- `src/common`：协议、网络、错误处理。
- `scripts`：构建、配置、诊断脚本。
- `docs`：架构、界面、安全说明。
- `third_party/libjpeg-turbo`：JPEG 编解码。
- `dist`：发布产物。

## 许可证

GPL-3.0，见 `LICENSE`。

# 安全说明

LanStream 是开源屏幕镜像工具（GPL-3.0）。本文说明它的正常行为、为何可能被安全软件误报、以及用户如何自行核查、提交误报。**本项目不为 exe 签名，也不做任何检测规避。**

## 1. 正常行为清单

- 屏幕采集：使用 Windows DXGI Desktop Duplication 抓取桌面画面，压缩为 JPEG。
- 网络发送：UDP 模式向配置的目标 IP 和端口发送画面，常规 UDP 默认端口为 4456；ETHER 模式以 EtherType 0x88B5 原始以太网帧发送（需 Npcap + 管理员）。
- NDI：选择 NDI 模式时调用本地 NDI Runtime 发现、发布或接收画面。
- 截图：用户开启后，将画面写成 PNG 到设置的本机目录。独立截图可用系统最后输入活动时间作为条件。
- 更新检查：查询项目的版本标签，打开下载页由用户操作。
- 共享内存：接收端把解码帧写入 Local\LanStreamFrame_v1 共享内存；仅供本机进程读取。
- 日志：GUI 和引擎在 exe 旁的 `logs` 目录写文本日志；可通过界面查看和复制。
- 子进程管理：GUI 用 CreateProcessW + CREATE_NO_WINDOW 启动自身（同一 LanStream.exe，带 --engine sender/receiver 与绝对路径 --config），stdout/stderr 重定向到日志；用 Job Object 绑定子进程，窗口关闭时结束引擎，**防止引擎残留占用 UDP 4456 端口**。这是正常父子进程管理，不是隐藏注入或持久化。
- 服务状态只读：GUI 用 OpenSCManagerW(SC_MANAGER_CONNECT) + OpenServiceW(L"npcap", SERVICE_QUERY_STATUS) 查询 Npcap 服务状态，仅用于诊断提示，不创建/修改/删除服务。
- 打开日志/目录：GUI 用 ShellExecuteW(L"open", ...) 打开日志文件或所在文件夹，非下载执行。

**明确不做**：开机自启、计划任务、注册表写入、系统服务安装、驱动安装、下载执行、自动提权、全局快捷键、注入/钩子/远程线程、键盘记录、反沙箱/反调试、混淆/加壳。

## 2. 为什么可能被误报

- 屏幕采集：DXGI 抓屏是截图/远程桌面类软件的常见行为，启发式引擎会关注。
- 原始以太网帧：ETHER 模式直接构造 0x88B5 帧，类似抓包/注入工具。UDP 模式不产生此行为。
- Npcap 驱动：ETHER 依赖 Npcap 的 wpcap.dll / packet.dll / npf.sys，安全软件常关注这类驱动。UDP 模式完全不需要 Npcap。
- 高频 UDP：以 240 FPS 向 4456 端口发送分片，流量特征可能被误判为 DoS/扫描。
- 未签名：exe 当前无 Authenticode 签名，SmartScreen 与部分杀软会降低信誉分。签名由用户自行处理，本项目不伪造、不冒充厂商。

## 3. 用户自查方法

哈希（PowerShell）：

```powershell
Get-FileHash -Algorithm SHA256 .\LanStream.exe
```

在 exe 所在目录运行。若对应发布页公布了 SHA-256，可与其比对。自己构建时可用同一次构建生成的 `dist/SHA256SUMS.txt`。

签名状态：

```powershell
Get-AuthenticodeSignature .\LanStream.exe
```

当前唯一 exe 为 NotSigned（未签名），这是预期状态，不代表中毒。

## 4. 误报提交入口与材料

- Microsoft Defender 误报提交：https://www.microsoft.com/en-us/wdsi/filesubmission
- 其他厂商：在对应杀软官网搜索「误报提交 / false positive submission」。

提交时建议附：

1. LanStream.exe、版本号和实际计算的 SHA-256；
2. 杀软的报警名称与截图；
3. 本文件（SECURITY.md）与项目地址；
4. 说明：开源 GPL-3.0 屏幕镜像工具，未签名，用户自行签名。

**不要**为了「过杀软」而关闭 Defender 或添加排除项；正确做法是提交误报并对 exe 签名。

## 5. 签名命令模板（用户自行执行）

本项目不替用户签名。用户取得代码签名证书后，可按需执行（示例）：

```cmd
signtool sign /f your-cert.pfx /p YOUR_PASSWORD /tr http://timestamp.digicert.com /td sha256 /fd sha256 dist\LanStream.exe
```

时间戳服务 URL 按证书供应商实际提供的值替换。

## 6. Npcap 说明

- ETHER 模式需要 Npcap 和管理员权限。NDI 模式加载 NDI 运行库。官方与备用入口见 [README](../README.md#可选依赖)。
- 本机 system32\wpcap.dll、packet.dll 实测 Authenticode Status=Valid，Signer=CN=Nmap Software LLC, O=Nmap Software LLC, L=Beaverton, S=Oregon, C=US。
- 这是第三方依赖的签名状态，**不代表本程序已签名**。

## 7. 安全链接选项（构建）

单 exe 显式链接 /GUARD:CF /DYNAMICBASE /NXCOMPAT /HIGHENTROPYVA，静态 CRT（/MT），无动态 VC 运行库依赖。未启用 /CETCOMPAT（需 Win10 1903+ 与 CPU 支持，兼容性优先，未强制）。

## 8. 编码说明

.rc、README、控制面板脚本含中文编码敏感内容；GUI 版本资源已改为纯 ASCII，避免 rc.exe 在中文系统上按本地代码页解码产生乱码。
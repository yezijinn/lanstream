# LanStream 回归测试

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

在单独的空目录启动。原场景只传 00177.png 的绝对路径。独立运动场景按顺序传 00177.png、10257.png、10255.png 三个绝对路径，代表双人原图、站姿、低姿态。启动后会暂时把指针限制在测试窗口，退出时释放，Esc 可中止。外层控制器必须监测窗口进程并在退出时立即关闭手机输出和收流。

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

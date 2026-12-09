# LanStream 回归测试

在 Visual Studio 2022 的 x64 开发人员命令提示符里，从仓库根目录执行。

```bat
cl /nologo /std:c++17 /EHsc /utf-8 /O2 /W4 /WX /MT tests\frame_reassembly.cpp /Fo:"%TEMP%\LanStream-frame-test.obj" /Fe:"%TEMP%\LanStream-frame-test.exe"
"%TEMP%\LanStream-frame-test.exe"
```

测试覆盖分片顺序、重复分片、不同来源的相同帧序号、元数据冲突、超时和序号回绕后的淘汰。通过时进程返回 0。

实机验收使用相同的动态画面和编码参数。延迟从 DXGI 取得新帧计到接收端发布共享内存。单机可直接对比同一 QPC 时钟的记录。双机可由接收端在帧发布后发回确认，让发送端用自己的时钟计算包含确认回程的耗时上界。记录首帧和稳态结果，连同帧率、异常数、CPU 时间及私有内存一起比较。

测试条件、近期实机结果及延迟统计口径见 [测试与验收报告](../docs/LanStream-测试与验收报告.md)。双机若使用独立时钟逐帧相减，需要先校准两端时钟并报告校准方法。

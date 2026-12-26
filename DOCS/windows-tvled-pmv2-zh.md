# Windows TV-led 原生坐标准入（实验源码）

4K 载体必须逐像素输出。Windows DPI 虚拟化会使非 DPI-aware 进程读取到不同于实体信号的逻辑桌面尺寸，不能通过放宽尺寸检查解决。

- test/windows-tvled-dpi.h：进程入口设置 Per-monitor v2，验证线程 DPI 上下文。
- test/windows-tvled-dxgi-probe.c：独立只读验证，无窗口、无实际模式设置。
- test/windows-tvled-hdmi.c：同一 adapter、监视器、GDI/DisplayConfig 路径、实体信号、完整时序和 backbuffer 均必须匹配；未知状态失败关闭。
- 公开 QA 构建仅支持离屏或模拟验证，不允许任何真实 HDMI 模式/全屏切换。设备实例、测试片源、屏幕日志和构建产物须保留在本地，不纳入源码树。

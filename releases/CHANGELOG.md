# TetherXDR 版本迭代日志 (CHANGELOG)

所有里程碑版本均在 `releases/<version>/` 下独立归档（含版本说明、配置快照与构建产物清单），便于随时回溯对比与排错。

| 版本 | 日期 | 状态 | 核心里程碑 | 实测端到端延迟 |
| :--- | :--- | :--- | :--- | :--- |
| `v0.1.0-alpha` | 2026-12-02 | 开发中 | 有线 `usbmuxd` + 直连网卡双通道骨架、VDD 自动热插拔 `2420×1668@120Hz`、DXGI 零拷贝 + NVENC 10-bit HEVC、iPadOS VideoToolbox 硬解 + Metal 120Hz 全屏渲染 + 延迟 HUD + 双语控制面板 | 待真机实测 |
| `v0.1.0-alpha.9` | 2026-12-03 | 已归档 | 双端构建 9、复用 Windows 码流缓冲、iPad 并行 HEVC 解码、有线后台保留拓扑、Windows Ink 笔事件状态修复 | 18 秒有线滚动呈现中位 119.986 FPS |
| `v0.2.0-beta` | 规划中 | 待启动 | 双流纯硬解 4:4:4 10-bit、完整 Display P3 / HDR10 (XDR) 管线、分辨率/刷新率/竖屏/镜像切换、WASAPI 48kHz 零延迟音频 | 待实测 |
| `v0.3.0-rc` | 规划中 | 待启动 | Apple Pencil Pro 240Hz（压感/倾角/悬停/滚转/轻捏双击）+ 10 指触控 + Windows Ink `UIAccess` 注入 | 待实测 |
| `v1.0.0` | 规划中 | 待启动 | 休眠唤醒自愈重连、OLED 烧屏护屏完善、2 小时 120Hz 稳定性压测与正式封版 | 待实测 |

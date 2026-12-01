# TetherXDR 开发进度

2026-12-02。续作先读 [continuation_state.md](continuation_state.md)。本地工程位于 `E:/Antigravity/TetherXDR`。

| 项目 | 最新可重复验证 |
| --- | --- |
| Windows 主机 | MSVC 2022、SDK 22621、CMake 已安装。Release 控制面板已生成并打开，待机显示已检查。 |
| 视频编码 | 本机 RTX 4080 Laptop 的 D3D11 P010 平面视图通过；NVENC 实测单流及双流的首帧、帧间帧、强制 IDR。ffprobe 实际读出三帧 Main 10 / 10-bit，主流 2420×1668，附加色度流 2420×3336。当前用例只验证三帧，不测持续刷新率。 |
| 主机传输 | Windows 本地回环实测覆盖握手、音视频帧边界、非法版本、断开与重连。 |
| iPad 客户端 | [首次 macOS 构建](https://github.com/Xillerent/TetherXDR/actions/runs/46695530584)通过 Swift 回归和 Xcode 编译，已归档未签名 IPA；本地验证了 ARM64、Metal 库、包标识及 zip CRC。 |
| 有线环境 | 本机 Apple Devices 可用，实物 iPad 已配对。已安装已签名的 MttVDD，PnP 状态正常；显示器创建/恢复和设备上的画面以续作记录中的实测结果为准。 |

可重复执行 `windows/scripts/build_windows.ps1 -IncludeTests` 和 `windows/scripts/verify_windows.ps1`。原始日志与码流在 `windows/out/verification/`。首版待验项目包括持续 120 Hz、色彩/HDR、两端整体延迟、Pencil/触控、音频和休眠恢复。

## M4 有线首帧联调
Windows 发布包已更新，见 releases/v0.1.0-alpha.2/。正式引擎、回环客户端的双流首帧、静止桌面补发关键帧和断线重连通过；实物 iPad16,3 的只读 USB 请求通过。虚拟扩展屏上的动画色标分别经过单流与双流采集、硬件编码、FFmpeg 逐帧解码比对（12 帧，含堆叠 Cb/Cr）；前后显示布局一致。完整证据在 windows/out/verification/{vdd-real,host-stream,usb-real}/。iPad 真机画面及笔以 continuation_state.md 的实时记录为准。

# TetherXDR

TetherXDR 把 iPad 用作 Windows 的扩展屏或数位屏。项目以 11 寸 M4 iPad Pro 和带 NVIDIA NVENC 的 Windows 11 主机为主要实测组合。

[下载 v1.0.10 正式版（Windows 与 iPadOS）](https://github.com/Xillerent/TetherXDR/releases/tag/v1.0.10) · [无线连接与中继](docs/无线连接.md) · [贡献者](CONTRIBUTORS.md) · [安全问题报告](SECURITY.md)

## 连接与输入

- **移动端外设控制** 在 iPad 的「XDR → 设置 → 输入」中开启「Windows 输入转发」和「移动端外设控制」。支持常用 87 键、组合键、鼠标移动、拖放、滚轮和兼容鼠标的侧键。系统保留快捷键由 iPadOS 处理。用手指打开 XDR 菜单可暂停转发。选择 Windows 指针时，可在 5% 至 200% 间调整外接鼠标灵敏度，默认 40%。选择 iPadOS 指针时，速度由系统控制，点击位置与本地指针对齐。两种指针都可使用「反转外接鼠标滚轮」。默认关闭，方向与 iPad 系统一致。若滚动方向与习惯相反，请打开开关。设置自动保存，不影响屏幕上的虚拟滚轮。

- **有线**：USB 隧道或选配有线网卡直连。iPad 完成握手后，主机临时挂载 MttVDD。在 iPad 手动断开或退出 Windows 主机时回收扩展屏。iPad 应用进入后台时暂停串流并暂留扩展屏，回到前台自动恢复。
- **无线**：配对加密直连，可部署跨网中继。支持 1080p、1440p 和原画档，目标 30／60／90／120 FPS，可调视频码率。
- **画质**：兼容的主机和有线链路支持最高 120Hz，以及双流 HEVC 4:4:4 10-bit。实际呈现帧率取决于设备、连接和画质档位。
- **Apple Pencil**：转发 Windows Ink 压感、倾斜与支持设备的悬停和旋转。iPad「XDR → 设置」提供全局笔刷压力和独立的 ZBrush 压力强度。
- **手势快捷指令**：三指双击默认切换性能浮窗，四指双击默认关闭。两者可分别启停和绑定动作。

## 开始使用

1. 从同一个 GitHub Release 下载版本号一致的 Windows ZIP 与 iPadOS IPA。解压 Windows ZIP，运行包内的 `vdd/install_vdd.ps1` 安装签名的 MttVDD 驱动，然后打开 `TetherXDR.exe`。
2. 使用你的签名工具安装 iPadOS 的未签名 IPA，连接 USB 并打开 XDR。无线使用方法见上方连接说明。
3. 在 Windows 选择扩展屏位置，在 iPad「XDR → 设置」设置笔刷压力和手势。

## 目录说明
- [docs/](docs/) — **独立文档与排错知识库**：完整架构原理、编译与自签名教程、避坑排错手册、全周期开发日志。
- [releases/](releases/) — **独立版本迭代目录**：每个迭代版本均独立封存产物、配置快照与变更说明，随时可回滚对比。
- [`releases/README.md`](releases/README.md) — 构建、归档、最新版本入口与历史版本选择说明；[`releases/latest.json`](releases/latest.json) 列出实际存在的 Windows/iPadOS 包。
- [protocol/](protocol/) — Windows 端与 iPadOS 端共享的二进制通信协议规范与头文件。
- [windows/](windows/) — Windows 端 C++20 核心引擎、WebView2 双语控制面板、VDD 集成与自签名脚本。
- [ipados/](ipados/) — iPadOS 端 Swift + Metal + VideoToolbox 原生应用及 XcodeGen 配置。
- [.github/workflows/build-ipados.yml](.github/workflows/build-ipados.yml) — 免 Mac 的 GitHub Actions 云端无签名 `.ipa` 自动构建流水线。

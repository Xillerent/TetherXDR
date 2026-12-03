# TetherXDR

面向 **11 寸 iPad Pro（2024 / M4，Ultra Retina XDR 串联 OLED）** 与 **Windows 11（NVIDIA RTX 4080）** 深度定制的有线超低延迟高画质画面扩展与数位屏套件。

## 核心特性目标
- **原生点对点分辨率与高刷**：`2420 × 1668 @ 120Hz`（264 ppi），ProMotion 锁 120Hz，全屏无黑边沉浸显示。
- **高色深与近无损画质**：
  - 10-bit Display P3 广色域 & HDR10 / XDR 高动态范围（依托 Windows 11 `IddCx 1.10` + RTX 4080 DXGI 1.6 零拷贝 + M4 Metal `rgba16Float` EDR）。
  - 专为 RTX 4080 双 NVENC + M4 设计的**双流纯硬解 4:4:4 10-bit** 模式（100% 硬件编解码，零 CPU 软解发热，代码红蓝细字与 3D 线框锐利如原生屏）。
- **有线双通道与即插即用**：
  - 默认 **自动模式**：优先探测高速有线直连网卡（USB-C 网卡直连 / 雷电桥接），无则毫秒级自动回退到 **USB 隧道（`usbmuxd`）**。
  - 插线自动创建虚拟显示器并连接、拔线自动销毁并还原主屏窗口布局、休眠/唤醒自动重连。
- **Apple Pencil Pro 全特性数位屏 + 多点触控**：240Hz 压感、倾斜、悬停、笔身旋转（`rollAngle`）、轻捏/双击映射至 Windows Ink，以及 10 指触控与防手掌误触。
- **可选零延迟有线音频**：WASAPI Loopback 48kHz 无压缩 PCM（0 ms 编解码延迟）直传 iPad 四扬声器。
- **专业体验细节**：中英双语界面、可开关的分项毫秒延迟悬浮窗、OLED 防烧屏纯黑休眠保护。

## 目录说明
- [docs/](docs/) — **独立文档与排错知识库**：完整架构原理、编译与自签名教程、避坑排错手册、全周期开发日志。
- [releases/](releases/) — **独立版本迭代目录**：每个迭代版本均独立封存产物、配置快照与变更说明，随时可回滚对比。
- [`releases/README.md`](releases/README.md) — 构建、归档、最新版本入口与历史版本选择说明；[`releases/latest.json`](releases/latest.json) 列出实际存在的 Windows/iPadOS 包。
- [protocol/](protocol/) — Windows 端与 iPadOS 端共享的二进制通信协议规范与头文件。
- [windows/](windows/) — Windows 端 C++20 核心引擎、WebView2 双语控制面板、VDD 集成与自签名脚本。
- [ipados/](ipados/) — iPadOS 端 Swift + Metal + VideoToolbox 原生应用及 XcodeGen 配置。
- [.github/workflows/build-ipados.yml](.github/workflows/build-ipados.yml) — 免 Mac 的 GitHub Actions 云端无签名 `.ipa` 自动构建流水线。

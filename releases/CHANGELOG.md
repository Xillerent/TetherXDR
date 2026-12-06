# TetherXDR 版本迭代日志 (CHANGELOG)

面向用户的逐版更新说明和可下载附件见 [GitHub Releases](https://github.com/Xillerent/TetherXDR/releases)。

## v0.1.0-alpha.33 · Build 35 · 2026-12-06

- Windows 支持用核显渲染虚拟扩展屏，用 NVIDIA 显卡编码。遇到虚拟屏激活后主屏掉帧的设备，可将 MttVDD 渲染适配器改为核显。
- 跨显卡连接优先由 Windows Graphics Capture 直接向编码显卡交付画面。该方式不可用时，Windows 通过桌面复制回退到跨显卡复制，并尽量只复制变化区域。
- 在 RTX 4080 Laptop GPU 和 Intel UHD Graphics 的测试机上，USB 扩展屏以 2420×1668 双流 4:4:4 工作。全屏动效压测期间，iPad 实际呈现多数约 114–120 FPS，主屏恢复到连接前的帧率。
- iPad 的 WebRTC 设置可直接经 USB 读取配对密钥。若连接尚未建立，再次应用设置会重试当前连接模式。

## v0.1.0-alpha.32 · Build 34 · 2026-12-05

- Windows 与 iPadOS 同版本归档。最新 Windows 启动入口使用同一版本号下已归档的双端包。
- iPad 性能浮窗可选显示本次流量、往返延迟，以及 TCP 下行重传或 WebRTC 视频丢包。手动断开后重新累计流量。
- 自定义虚拟按键支持单项和批量隐藏、恢复及删除，可调浮动按键不透明度。
- Windows 调整 Tailscale TCP 发送窗口，并为 90 Hz 及以上的无线 HEVC 使用 NVENC P2。编码时间已对照测量，端到端表现仍取决于 UDP 直连或中继路径。
- 包含 WebRTC 公网连接原型。原型需要可达的信令服务，支持直连与 TURN。

## v0.1.0-alpha.23 · 2026-12-04

- 恢复 iPad 后台保活。进入后台后暂停串流、保留扩展屏和布局。回到前台自动恢复画面。
- 明确区分后台暂停和手动断开。手动断开立即移除扩展屏，Windows 仍保存断开的开机拓扑。
- 全局 Apple Pencil 压力说明采用与 ZBrush 一致的设置页脚注。

## v0.1.0-alpha.22 · 2026-12-04

- 修复 Windows 启动后遗留扩展屏的问题。保存的 Windows 拓扑将 MttVDD 保持为断开，活动会话使用临时挂载。iPad 握手失败、断开或进入后台时撤回扩展屏。
- 增加全局 Apple Pencil 压力强度，范围 50–300%，默认 100%。ZBrush 专属压力继续独立配置。
- 增加独立配置的三指和四指双击，默认仅开启三指双击并绑定性能浮窗。可改为打开设置、请求关键帧或切换 OLED 护屏。
- 升级并固定 GitHub Actions 版本，加入 Dependabot 自动更新配置和安全报告入口。

## 较早里程碑

所有里程碑版本均在 `releases/<version>/` 下独立归档（含版本说明、配置快照与构建产物清单），便于随时回溯对比与排错。

| 版本 | 日期 | 状态 | 核心里程碑 | 实测端到端延迟 |
| :--- | :--- | :--- | :--- | :--- |
| `v0.1.0-alpha` | 2026-12-02 | 开发中 | 有线 `usbmuxd` + 直连网卡双通道骨架、VDD 自动热插拔 `2420×1668@120Hz`、DXGI 零拷贝 + NVENC 10-bit HEVC、iPadOS VideoToolbox 硬解 + Metal 120Hz 全屏渲染 + 延迟 HUD + 双语控制面板 | 待真机实测 |
| `v0.1.0-alpha.9` | 2026-12-03 | 已归档 | 双端构建 9、复用 Windows 码流缓冲、iPad 并行 HEVC 解码、有线后台保留拓扑、Windows Ink 笔事件状态修复 | 18 秒有线滚动呈现中位 119.986 FPS |
| `v0.1.0-alpha.10` | 2026-12-03 | 已归档 | 笔悬停与笔尖接触分离，限制陈旧悬停造成的掌拒，Windows 注入恢复，iPad 增加恢复笔和触控 | 真机验收记录见接力文件 |
| `v0.2.0-beta` | 规划中 | 待启动 | 双流纯硬解 4:4:4 10-bit、完整 Display P3 / HDR10 (XDR) 管线、分辨率/刷新率/竖屏/镜像切换、WASAPI 48kHz 零延迟音频 | 待实测 |
| `v0.3.0-rc` | 规划中 | 待启动 | Apple Pencil Pro 240Hz（压感/倾角/悬停/滚转/轻捏双击）+ 10 指触控 + Windows Ink `UIAccess` 注入 | 待实测 |
| `v1.0.0` | 规划中 | 待启动 | 休眠唤醒自愈重连、OLED 烧屏护屏完善、2 小时 120Hz 稳定性压测与正式封版 | 待实测 |

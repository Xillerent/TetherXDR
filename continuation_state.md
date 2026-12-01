# TetherXDR 续作入口

更新 2026-12-02 00:51（UTC+8）。根目录 E:/Antigravity/TetherXDR，远端 https://github.com/Xillerent/TetherXDR （已核私有 / Actions 启用）。
- Git 首提交 ec46c7a 已推 main，包含 iPad/协议/工作流。Windows 改动尚在工作树，恢复时先读 git status、验证最新备份。
- 已写：NVENC HEVC Main10 P010 单/双流，匹配 2420×1668/堆叠色度；DXGI exact-output 与故障处理，主机握手与输入时序、transport 帧边界及断开处理，iPad Annex-B 与双流配对及回归测试。另有本地 GPU/loopback 测试。当前不能宣称构建、硬编或实机通过。
- 正在运行：VS 2022 C++/Windows SDK/CMake 安装，winget 工具会话 18685（可能结束，查 vswhere、%TEMP%/dd_setup_*.log）。iPad 云端构建 https://github.com/Xillerent/TetherXDR/actions/runs/46695530584 。Git 登录完成；项目内不存令牌。
- 验证：HLSL 两段本地编译成功；FFmpeg 已解码 iPad 回归用 Main10 样本。本机 usbmux 服务响应，USB 设备数 0，未安装 MttVDD。无桌面拓扑变更。
- 备份：E:/Antigravity/TetherXDR.checkpoints/（最新 ZIP 含依赖、源码、校验清单）；证据 E:/Antigravity/TetherXDR/windows/out/verification/。
- 下一步：等 VS 完成，运行 windows/scripts/build_windows.ps1 -IncludeTests；修正编译，运行 GPU/transport 和目标应用实窗检查。跟进 macOS 构建失败日志；成功 IPA 须下载、校验、归档。最后连接实机。
- 最近额度 00:51 五小时剩余 14%，每周剩余 25%；已进入频繁检查点模式。未签发 Alpha。
- Windows 构建等待工具会话 41306：SDK 安装完成后会运行 build_windows.ps1 -IncludeTests，写 windows/out/verification/build-release-01.log。Windows 发布脚本已限制仅打包 EXE 和界面，避免把用户 WebView 配置打进 ZIP。复核 macOS run 46695530584 仍排队。
## 最近检查点
2026-12-02 01:05 +0800 驱动实测 windows/out/verification/vdd-lifecycle-01.log 通过。测试前已经存在一个 2420×1668@120Hz 的 MttVDD 输出，测试后显示标识、尺寸、刷新、位置及状态均恢复。故仅证明使用已有输出及拓扑恢复；从零个新建、拔线移除仍待验证。驱动接受 PING 写入但没有返回 PONG。iPad 软件已通过云端编译且设备已信任；准备 Sideloadly。

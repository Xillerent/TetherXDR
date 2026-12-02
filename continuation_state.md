# TetherXDR 接力记录

2026-12-02 21:44 UTC+8。工作目录 D:/BaiduNetdiskDownload/Codex/TetherXDR/TetherXDR。检查点在同级 TetherXDR.checkpoints，本次文件名末尾为 build6-pause-120fps.zip。分支 perf/m4-frame-pacing。用户要求本次收尾保存，持续 120 FPS 留到下次。

- 双端交付在 releases/v0.1.0-alpha.6/binaries/，artifacts.json 保存两包字节数和 SHA-256。逐份复核哈希、CRC、Windows 包内 EXE/UI 和 iPad 构建号通过。iPad CI 46893081885 成功，构建源提交 c387b7670ef7ace2398d827dfba7db0d8077d018。本次通过 USB 再次确认 iPad16,3 已安装构建 6。Windows 开发入口 windows/scripts/build_windows.ps1 -Config Release -IncludeTests。
- 实机连接故障为 MttVDD Code 43 与已存在但未附加的虚拟输出。只重启该设备后，使用 CCD 单独附加虚拟屏。退出仅恢复本程序附加的输出。活动路径证据 windows/out/verification/wired-session/app-connected.txt 和 app-closed.txt：串流时仅 MAG 与 iPad，退出仅 MAG，内屏保持断开。此刻主机已关闭，虚拟屏已分离，没有进行中的构建或签名。启动开发主机 windows/out/build-release/Release/TetherXDR.exe 可继续。
- Windows 标题与分辨率说明、双端链路报告及菜单开关已实现。USB 端口 EX_V2 报 SuperSpeedPlus 或以上（≥10 Gb/s 级），确切物理线速、线材额定规格未测。资料与测试在 windows/out/verification/link/。真实界面原图在 windows/out/verification/wired-session/host6-connected.png、ipad-live.png、ipad-build5-menu.png，后两张 2420×1668，无损优化后约 3.0/2.9 MB。
- 实笔和多指经过 build5 真机到 Windows 原生 WM_POINTER 画板验收：8 次落笔及抬笔、9 次触点按下及抬起、实际同时 4 指、压力峰值 720/1024，记录含倾角。测试窗口已关闭。windows/out/verification/input/input_pointer_qa.log；十指动态模拟通过，未实测十指或量化与原生 iPad 的手感差异。构建6沿用该输入代码。
- 唯一待续用户问题：持续实际呈现 120 FPS。当前同步 120 Hz；旧版客户端 + 修复主机的 16 秒约 120 Hz 动画，中段 14 个窗口 host 99.73、iPad 60.00 FPS 中位数，编码 9.68 ms。windows/out/verification/wired-session/motion.log 与 motion-perf.log。build5 真机 HUD 也曾读到实际内容约 60 FPS。不要把这些不同版本的采样称为 build6 正式基准。
- 下次获得授权后，从已装构建6和同一线缆复用 --motion-only 场景，分段测采集、双流编码、解码和实际 Metal 呈现，再定位限制。Windows GPU/回环见 wired-session/release6-tests/；双端现用同一输出判据。另有一处构建完成后保存的 MetalVideoRenderer.swift 变动，细化 BT.2020 的 PQ 检查，未包含在已安装 IPA，可在下次 iPad 构建时带入。构建6判断 P3 或 BT.2020 色域元数据，无面板电气测量。
- 最近账户读数 21:44 UTC+8，五小时剩余42%，每周剩余75%。历史迁移基线提交 31a6bc0；旧版本与各阶段证据已保存在前序检查点。

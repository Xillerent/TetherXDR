# TetherXDR alpha.10 接力记录

2026-12-03 15:21 UTC+8。工程 D:/BaiduNetdiskDownload/Codex/TetherXDR/TetherXDR，基线 64e42d4。证据 windows/out/verification/alpha10。

- 已查明左置 iPad 的输入问题。真实笔压进了主机，PS 测试画布仍空白。Windows 桌面原点 (-2420,0)，探针发绝对坐标 (-1920,500) 时实际命中主屏 (2559,500)，加虚拟原点换算后同一输入命中 (-1920,500)。证据 coordinate-probe-result.log。Windows 现对笔坐标、触点坐标和触点边框做相同换算，显示矩形改变时丢弃旧触点。
- alpha.10 还修复了悬停打断落笔、掌拒残留、失败后重建 Windows 输入设备。iPad XDR 菜单新增“恢复笔和触控”，单独重建输入设备，视频流保持。
- Windows 修订版已运行 PID 53316，文件 windows/out/build-alpha10-origin/Release/TetherXDR.exe，TETHERXDR_INPUT_TRACE=1。Windows 输入回归含负坐标、新旧触点和迟到悬停，传输回环和输出判据均通过。双端包在 releases/v0.1.0-alpha.10/binaries，正式 runtime/windows/TetherXDR.exe 与实测 exe 哈希相同。早期候选包保存在 D:/BaiduNetdiskDownload/Codex/TetherXDR/TetherXDR.checkpoints/20261203-alpha10-before-coordinate-fix。
- iPad 构建 10 由用户手动安装，USB 工具核实版本 10，仍用 CI 47055622253 (SHA 7a6482be02013c404ded143820e072aaaaf23bb8) 同一 IPA。无需重装。手机路径处于左置，Photoshop 进程 36600，已通过实际连续变宽的笔画和压力日志验证，截图 photoshop-pressure.png（2442×1618）。
- ZBrush 2024 进程 47828，原本确认选中 WinTab，当前已改 WM_Event。保留用户 DemoAnimeHead，未代用户雕刻。等待用户把 ZBrush 放到 iPad 验证压力，并试手指触控/手动复位。显示前焦点记录 focused-apps-during-test.log。近期用量五小时剩余49%、每周50%。无在途构建或安装。

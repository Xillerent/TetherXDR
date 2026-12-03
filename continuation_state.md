# TetherXDR alpha.10 接力记录

2026-12-03 15:21 UTC+8。工程 D:/BaiduNetdiskDownload/Codex/TetherXDR/TetherXDR，基线 64e42d4。证据 windows/out/verification/alpha10。

- 已查明左置 iPad 的输入问题。真实笔压进了主机，PS 测试画布仍空白。Windows 桌面原点 (-2420,0)，探针发绝对坐标 (-1920,500) 时实际命中主屏 (2559,500)，加虚拟原点换算后同一输入命中 (-1920,500)。证据 coordinate-probe-result.log。Windows 现对笔坐标、触点坐标和触点边框做相同换算，显示矩形改变时丢弃旧触点。
- alpha.10 还修复了悬停打断落笔、掌拒残留、失败后重建 Windows 输入设备。iPad XDR 菜单新增“恢复笔和触控”，单独重建输入设备，视频流保持。
- Windows 修订版已运行 PID 53316，文件 windows/out/build-alpha10-origin/Release/TetherXDR.exe，TETHERXDR_INPUT_TRACE=1。Windows 输入回归含负坐标、新旧触点和迟到悬停，传输回环和输出判据均通过。双端包在 releases/v0.1.0-alpha.10/binaries，正式 runtime/windows/TetherXDR.exe 与实测 exe 哈希相同。早期候选包保存在 D:/BaiduNetdiskDownload/Codex/TetherXDR/TetherXDR.checkpoints/20261203-alpha10-before-coordinate-fix。
- iPad 构建 10 由用户手动安装，USB 工具核实版本 10，仍用 CI 47055622253 (SHA 7a6482be02013c404ded143820e072aaaaf23bb8) 同一 IPA。无需重装。手机路径处于左置，Photoshop 进程 36600，已通过实际连续变宽的笔画和压力日志验证，截图 photoshop-pressure.png（2442×1618）。
- ZBrush 2024 进程 47828，原本确认选中 WinTab，当前已改 WM_Event。保留用户 DemoAnimeHead，未代用户雕刻。等待用户把 ZBrush 放到 iPad 验证压力，并试手指触控/手动复位。显示前焦点记录 focused-apps-during-test.log。近期用量五小时剩余49%、每周50%。无在途构建或安装。
- 15:24 UTC+8。针对左置 iPad 的修订版已收到实机手指点按及完整、变化的笔压，Photoshop 实际画笔通过。ZBrush 已在左边虚拟屏实机显示，原图 ipad-zbrush-test.png 为 2420×1668 无损 PNG，1,956,614 字节。测试时段 Windows 也收到笔压，但单张正面模型截图还不足以判断是否有雕刻深浅变化。WM_Event 配置已用 Ctrl+Shift+i 保存，ZBrush 弹窗确认配置将在以后启动时恢复。已向用户询问 ZBrush 轻重笔压的实际结果。手动“恢复笔和触控”尚未收到实机复位包。
- 15:32 UTC+8。用户明确反馈 ZBrush 可见雕刻来自手指，Pencil 在 ZBrush 起初有压力、随后又丢失。撤销此前对该雕刻画面的笔压归因。Windows 的 ButtonProbe 比较显式和默认按钮标记：两种都收到 pressure=537、flags=0x16017、button=1、兼容 WM_LBUTTONDOWN。真实输入后几笔有些压力峰值仅 0.08，但也交替存在 .31/.38/.43。不能仅据此归因故障。
- 用户外出，允许继续探索，iPad 可能离线，当前不替换其已安装的架构正常 alpha.10。候选 alpha.11 将在 Apple 估算压力通道中接收补正，同时只在短窗口内按原序提交；已发送笔点不重放。ZBrush Stylus 需用户回来做受控对照，当前模式未通过端到端长期稳定性验收。
- 15:36 UTC+8。五小时剩余15%、每周45%，进入每个有意义步骤立即保存。alpha.11 源已写入：估算压力 FIFO 最多额外等 8ms，只订正还未发送的同一采样，保留笔画顺序，断线或取消时清理；Windows 日志分离了 Down 和 Move 压力；CI 增加纯 Swift 回归测试。尚未运行 CI 或构建。CI 准备脚本在 windows/out/verification/alpha11，下一步运行该目录 stage_ci.py、ci.py 和 Windows Release，输出候选包，不覆盖当前 alpha.10 发行版。测试与真机限制见上；iPad 不必一直在线。
- 15:38 UTC+8。alpha.11 Windows Release 编译通过，InputInjector、输出判据、传输回环均通过；Windows 候选 ZIP 在 releases/v0.1.0-alpha.11/candidate。CI 47059420209 (精确源 43d43ad911da06af9c7d132f05cc08f05b1cd453) 已派发，iPad IPA 和 Swift 回归测试结果待出。当前运行的 Windows 仍是 alpha.10，未替换用户设备。
- 15:40 UTC+8。alpha.11 双端候选包已核验并放在 releases/v0.1.0-alpha.11/candidate；README 记录安全的下一步实笔测试，latest.json 仍指向 alpha.10。CI 47059420209 的 Swift 压力 FIFO、串流就绪、VideoToolbox 和 iPadOS 编译均通过。Windows 原生接收探针跑了八笔，每笔 Down/Up 各一次、六个移动、压力143–860/1024，期间交叉注入两次触摸；证据 repeated-pointer-probe.log。真实 ZBrush 间歇失压未实机验收，用户外出，alpha.11 未安装、未启动。观察到 15:39 用量为五小时剩余99%、每周100%。现有 Windows 进程仍为 alpha.10 PID 53316，无在途 CI 或安装。

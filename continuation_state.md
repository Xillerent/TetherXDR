# TetherXDR alpha.9 接力记录

2026-12-03 14:46 UTC+8。工程 D:/BaiduNetdiskDownload/Codex/TetherXDR/TetherXDR，基线 cfa493f。证据目录 windows/out/verification/alpha9。

- 双端 0.1.0-alpha.9 / 构建 9 已归档至 releases/v0.1.0-alpha.9/binaries，ZIP、IPA、版本和 artifacts.json 的 SHA-256 已核验。Windows 实测 exe 为 releases/v0.1.0-alpha.9/build/windows/Release/TetherXDR.exe，目录上的运行实例 PID 50456。正式 runtime/windows/TetherXDR.exe 已准备且与实测 exe 哈希相同。双击 releases/Open latest Windows.cmd，旧版通过 releases/select_release.ps1 选择。
- macOS CI 47051166265 (源 f215f561895023a045ed03c5e60c62693a306d25) 已通过，USB 核验实际 iPad 已安装构建 9。Windows Release、输入回归、传输回环、输出判据、光标合成检查通过。Sideloadly 保持运行。
- 18 秒画面滚动，原生 2420×1668、120 Hz、10-bit 双流 4:4:4。双端 9 实际呈现中位119.986、平均118.127、最低115.771 FPS。Windows9＋iPad8 中位119.884 FPS，换成 iPad9 后视频排队中位 11.591→9.050 ms。一轮 Windows 进程工作集约198–199 MiB，旧版约201 MiB。CPU 样本很低，本次没有证明总体 CPU/GPU 占用下降。P3/宽色域元数据仍未确认。
- 真实 USB 切 iPad 到其他 app 约15秒，主屏 MAG 和 MTT 虚拟屏设备路径前后以及后台期间一致；回前台重新打开后握手至第一帧0.266秒。详见 background-trial-verified.log 和 topology-*.txt。iPadOS 后台可能挂起或回收进程，当前解决主屏连带重排问题；已在后台被终止时主机无法区分强制划掉和挂起。拔线或退出 Windows 端可结束保留。
- Photoshop 2024 旧配置 UseSystemStylus 0，已备份在 Photoshop2024-PSUserConfig-before.txt 并改为 Windows Ink。Photoshop PID 44580，iPad 虚拟屏上的测试文档未标题-1 可见连续笔画与同笔线宽变化，完整窗口验收图 photoshop-pressure.png (2442×1618，308561 字节)。保留测试画布和串流，未关闭用户应用。
- Windows 完整窗口图 windows-live.png 1060×780、103708 字节；iPad 实际输出图 ipad-live.png 2420×1668、1084478 字节，保留无损原图。近期用量五小时剩余77%、每周55%。无在途构建或安装，准备最终检查点。

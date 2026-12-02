# TetherXDR 接力记录

2026-12-03 02:33 UTC+8。工程 D:/BaiduNetdiskDownload/Codex/TetherXDR/TetherXDR。Windows alpha.7 在 windows/out/build-release/Release/TetherXDR.exe 运行，PID 36088。iPad16,3，iPadOS 27.0，USB 已验证安装 build7；当前已连接。旧版留在 releases/v0.1.0-alpha.6。

- 已完成原生 2420×1668 @120、10-bit 双流 4:4:4 高刷改动。Windows 高刷双流选择 NVENC P1，修正计时器累积漂移；iPad 使用 3 个 drawable，修复新解码帧打断已准备帧的竞态，记录回调/解码/提交/呈现速率。
- 双端包和 SHA256：releases/v0.1.0-alpha.7/artifacts.json；macOS CI 46938744252 成功，iPad 源 4c93d487。已核验 CRC、iPad 构建号、Windows EXE/UI、协议兼容。GPU、回环和格式检查见 windows/out/verification/promotion120/regression。
- 同一台 iPad，同一线缆及原生双流。旧版主机97.858 / iPad60.000 FPS；新主机配旧 iPad 119.960 / 59.999 FPS。新版双端 90 秒动态图案 10800 次绘制，87 个稳态样本中 iPad 呈现中位118.046、平均117.825、最低96，79 个达到114。原始与摘要在 windows/out/verification/promotion120/final7-90s-perf.log、final7-90s.json。记录来自实际 Metal 呈现回调；未用外部仪器逐帧测面板。
- 真机原始截图 windows/out/verification/promotion120/final7-visual-ipad.png 已看图，HUD 同步、内容、主机均120；未确认 P3/宽色域元数据。Windows 原图 final7-windows.png 已看图。固定时基首次候选窗口隐藏重启后显示不完整，已通过正常启动重开并验证窗口。早期 stdout 空的场次未用作正式数据，正式基准显式写持久报告。
- 最近额度 02:32:51：五小时剩余8%、每周59%。已达频繁检查点阈值。另一个复杂滚动图案尚待基准工具编译和真机验收；可复用同目录 measure7.py 加 --scroll 实测；发布包及以上结果已完整。最近完整检查点在相邻 TetherXDR.checkpoints；本阶段文件名包含 promotion7-lowquota。无运行中的 CI、签名或长测。

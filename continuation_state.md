# TetherXDR 接力记录

2026-12-03 02:54 UTC+8。工程 D:/BaiduNetdiskDownload/Codex/TetherXDR/TetherXDR。构建 8 已通过用户本次验收标准（iPad 实际内容帧率突破 60 FPS）。本次到此保存，后续性能优化待用户另行发起。

- Windows 已验收入口 windows/out/build-promotion8/Release/TetherXDR.exe。Windows 和 iPad 的发布包、快照、字节数和 SHA-256 在 releases/v0.1.0-alpha.8/。可从 Windows ZIP 恢复完整可执行目录。上一版 alpha.7 和更早版本在 releases 各版本目录。
- 已通过 USB 核验 iPad16,3 / iPadOS 27.0 安装构建 8。Swift 与 Metal 构建源 80c8e8ae68e553dba4a02f27d041e37884f1a658，macOS CI 46944054419 成功，Windows Release、输出判据与传输回环通过。早期一次 CI 测试变量重名已修正。
- Windows 高刷双流使用 P1 与固定时间步，iPad 使用三重 drawable 缓冲、最多两个待提交解码帧，收集排队时间。短测采用原生 2420×1668、120 Hz、10-bit 双流 4:4:4，18 秒整屏滚动。16 个稳态采样，iPad 呈现中位 117.028、平均 116.166、最低 110.004 FPS；显示回调中位 120.016 Hz，主机发送中位 119.894 FPS，队列等待中位 7.829 ms。实际帧率来自 Metal 已呈现回调，动态采样窗口非逐个对齐；未测面板物理扫描或保证所有场景帧率。
- 证据目录 windows/out/verification/promotion120/。final8-short.json、final8-short-perf.log、final8-short-motion.txt 和 final8-short-ipad.png（完整 2420×1668 原生无损 PNG，3,833,270 字节，已看图，HUD 显示实测内容 120 FPS）；build8/final8-host.png 为静态桌面时 Windows 应用原图。P3/宽色域元数据仍未确认。旧版对照 baseline6.json、final7-90s.json、baseline7-scroll90.json。重跑入口 measure7.py；设置 TXDR_BENCH_HOST_DIR=windows/out/build-promotion8/Release，运行 final8-short-new --seconds=18 --scroll --require-queue。
- 测试窗口和本次启动的 Windows 串流程序已正常退出。仅 MAG 外接屏活动，内屏仍断开；见 build8/resting-display.txt。iPad 已安装 build8；无进行中的基准、签名或 CI。
- 最近用量读数 02:54 UTC+8，五小时剩余86%，每周66%。完整检查点 D:/BaiduNetdiskDownload/Codex/TetherXDR/TetherXDR.checkpoints/20261203-025451-alpha8-ipad-rest-verified.zip。在归档后独立重读其中所有文件的 SHA-256 清单。

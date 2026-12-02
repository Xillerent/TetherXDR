# TetherXDR 续作入口

2026-12-02 10:31 UTC+8。工程 E:/Antigravity/TetherXDR，工作分支 perf/m4-frame-pacing。M4 iPad Pro（iPad16,3）的构建 3 已由用户确认颜色正常。稳定发布件与散列在 releases/v0.1.0-alpha.3/。历史源码断点 f3bee5892af9d7a74b2cc41ab36313873d483f26；本地全量归档及提取校验正在 E:/Antigravity/TetherXDR.checkpoints/ 进行，完成前可用 20261202-020316-225435-paused-before-full-archive.zip 与该 Git 断点恢复。

- 10:24 Windows 主机 PID 32020，windows/build/Release/TetherXDR.exe 已通过 USB 与 iPad 握手，2420×1668@120、双流，已发首帧。用户使用非雷电线，当前协商速率待独立核对。
- 主机采集与 NVENC、iPad 解码队列与帧率计数正在验证。iPad 构建 4 提交 0797b4f；Windows 候选在 windows/out/perf-release4/Release。实测材料保存至 windows/out/verification/perf-build4/、perf-encode/。尚未替换真机客户端。
- 历史双流样本中位数主机 67.95 FPS、iPad 60 FPS、编码 10.46 ms。旧 GPU 采样失真。下一步按同一动态负载分别测旧/新主机，切换单/双流，校验构建 4 与实际设备表现。持续 120 FPS、HDR 与 Pencil 压感未验。
- 用量 10:30 UTC+8，五小时剩余 46%，每周剩余 76%。
- 10:38 UTC+8 已验证旧本地全量包 20261202-0202-M4-Build3-full.zip，196925860 B，SHA256 8d1c4c891abd34d6d9e4473ac3dfe809805611a653ac0557437d03ba89ac6e62。Windows 当前端口实际 USB High-Speed 480 Mb/s，见 perf-host/usb-link.json。构建 4 已成功通过 Xcode CI 46795725453，unsigned IPA 在 releases/v0.1.0-alpha.4/binaries/，构建号4、SHA256 7438d894ff9974d0a96ed03c0a67d530b4a59f1bcb052fb08ec508b15d00ee98。旧程序经 120Hz 运动窗口核验发送 93.24，iPad 60 FPS。候选主机已运行于 windows/out/portable-alpha4/TetherXDR.exe PID 36880，单流超发至约180 FPS，修复中。VDD 色条探针首次未命中，正在检查测试窗口的真实可见性。最新用量五小时剩18%，每周剩71%。
- 10:40 UTC+8 用户确认已安装并打开 iPad 构建4；USB 主机已有非整数呈现帧率回报，符合新版计时。五小时剩余11%，每周70%，触发储存断点。真机 Windows 包是未限帧候选 D245DE3F…，单流约175 FPS，iPad 约60 FPS；工程将限制超出请求刷新的编码。修正后的 VDD 探针及高精度 120Hz 运动样本已重建，尚待重测。
- 10:42 UTC+8 用户在构建4的 iPad HUD 确认「同步」约120 Hz，真实内容约60 FPS。新 Windows 单流未限帧实机观测 172.714 FPS、iPad 60.002、编码 5.189 ms；本轮运动窗口日志为空，不能作受控场景对比。第二次窗口像素核对读到了全黑，故未宣称三路色条验收。源已加入主机限帧，临时主机 windows/out/portable-alpha4/TetherXDR.exe PID 46668 继续连接；新主机重链/打包/上机验证进行中。五小时剩1%，每周69%。旧全量归档与后续增量检查点均在 E:/Antigravity/TetherXDR.checkpoints/。

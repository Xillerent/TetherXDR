# TetherXDR 续作入口

2026-12-02 02:02 UTC+8，按用户要求暂停开发。工程 E:/Antigravity/TetherXDR；完整恢复包 E:/Antigravity/TetherXDR.checkpoints/20261202-0202-M4-Build3-full.zip，旁边 .sha256 和 .verify.json 记录校验。源代码断点分支 checkpoint/m4-build3-perf-20261202。已验 iPad 版本源提交 ffe645bba28ea8c9b4d032cfda0b40c73b8962a0。
- 已确认：11 英寸 M4 iPad Pro，iPad16,3 / iPadOS 27.0，第 3 版用户真机确认颜色完全正常。旧版的绿紫花屏曾在单流/双流均复现；独立 FFmpeg 和 Apple VideoToolbox 的八色条校验、Xcode CI 46707046762 通过。实机触控点击可用。
- 材料：releases/v0.1.0-alpha.3/binaries/ 保存最新可用 Windows ZIP 与未签名 ARM64 IPA；artifacts.json 记录大小和 SHA-256。旧版 ZIP/IPA 也保留。完整证据在 windows/out/verification/（真实窗口 PNG、用户原始 JPG、主/色度 HEVC、重建 RGB、CI 日志、色条及布局验证）；源、驱动、依赖、测试、构建树、工具环境也在完整本地包。账户密码及 Apple 私钥由用户/系统管理。
- 本机状态：暂停时运行 Windows 主机 PID 40040，windows/out/perf-baseline-build/Release/TetherXDR.exe，客户端已连接。没有重置桌面或关闭用户软件。该实例设置 TETHERXDR_PERF_TRACE=1，连接时同目录 tetherxdr.log 每秒追加采样；当前日志归档到检查点时刻。没有需继续监控的云端构建或压测命令。
- 性能断点：现用线材为用户确认的非雷电线。协商速率、线材额定速率、带宽上限和是否限帧均未测。双流 2420×1668、目标120Hz 下 12 个一秒样本中位数为主机发送 67.95 FPS、iPad 上报 60 FPS、编码 10.46 ms、提交 socket 写 0.15 ms。socket 写入时间并非端到端 USB 延迟。具体窗口及其他数字见 windows/out/verification/perf-host/saved-baseline.json。GPU engine 采样含超过 100% 的异常值，采样脚本汇总报 Argument types do not match；不作为实际 GPU 利用率或满载结论。运动窗口没有输出自己的实际绘制帧数。
- 已保存未验：Windows DXGI 指针合成通过隔离测试与全量构建，实体指针显示仍待单独确认；NVENC 注册复用、双路先提交再收割修改及原版/新版测试二进制都在 windows/out/verification/perf-encode/ 及 windows/out/perf-encode/，优化实测与资源收益待核验。iPad 接收背压、刷新率计时的最后状态见 windows/out/verification/perf-ipad/。已发布客户端为构建号3。
- 下次：先核对备份/分支与实际运行程序；读取 perf-host/、perf-encode/、perf-ipad/ 状态。确认实际 USB 协商速率与 iPad 刷新策略，修正采样后，在同机、同线、同内容下对比原版和候选编码器单/双流持续吞吐、P50/P95、呈现帧率和资源消耗；具备不同线材时再对照。持续120 FPS、HDR、Pencil 压感与长时间恢复仍未验收。
- 最近用量 02:00 UTC+8 五小时剩余17%，每周10%。无后续自动开发安排。
02:03 UTC+8 保存前实读五小时剩余3%、每周7%；已触发低额度完整检查点。

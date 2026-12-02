# TetherXDR 续作入口

2026-12-02 10:58 UTC+8。本轮结束，交付日常试用。工程 E:/Antigravity/TetherXDR；试用分支 perf/m4-frame-pacing。下次以用户的使用反馈为起点。

- 正在运行 windows/build/Release/TetherXDR.exe（PID 50244，SHA256 cf8bef03a5e81029ccfff0f1af0449668768fca5887d33ecb70960e0280ce445）。11 英寸 M4 iPad Pro（iPad16,3）构建 4 已由用户安装并打开。10:57 双流重连、2420×1668@120、首帧成功。日常运行已关闭每秒性能跟踪，没有持续压测。
- Windows 试用 ZIP、iPad 未签名 IPA 和散列在 releases/v0.1.0-alpha.4/。iPad 提交 0797b4f，CI 46795725453。验证在 windows/out/verification/perf-build4/，包含 trial.json、双流控制面板 final-host.png、资源 CSV、光标/回环测试与副流 P010 中性值 512 读回结果。首帧色条夹具在此显示布局读黑，本轮端到端逐像素回归尚未验收。构建 3 的实机色彩确认与旧发布包仍在。
- USB 当前为 High-Speed（标称 480 Mb/s）。用户观察 iPad 同步约 120 Hz。Windows 单流发送中位数 172.7 → 115.4 FPS，iPad 内容 60.0 → 59.2 FPS，详见试用记录。桌面短采样没有控制画面运动。雷电线尚未到货，线材影响与持续 120 FPS 均未验证。
- Git 断点和全部资源保存到 E:/Antigravity/TetherXDR.checkpoints/。旧完整包 20261202-0202-M4-Build3-full.zip 已验证，新试用包约定名 20261202-M4-alpha4-trial-full.zip，须以同名 .verify.json、.sha256 和包本体核验结果为准。最近用量 10:55 UTC+8，五小时余70%，每周余80%。

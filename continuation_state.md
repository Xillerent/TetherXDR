# TetherXDR 续作入口

2026-12-02 20:33 UTC+8。后续开发使用 D:/BaiduNetdiskDownload/Codex/TetherXDR/TetherXDR，此目录含 .git。相邻 D:/BaiduNetdiskDownload/Codex/TetherXDR/TetherXDR.checkpoints 保存本地检查点；两者的外层目录是 D:/BaiduNetdiskDownload/Codex/TetherXDR。试用分支 perf/m4-frame-pacing；迁移前的 alpha.4 源提交 60e820f20f5d8e317c0330f29b322ffaed2899ce。

- 当前 Windows 开发入口是 windows/scripts/build_windows.ps1 -Config Release -IncludeTests，生成 windows/out/build-release/Release/TetherXDR.exe。windows/build/Release 下仍保留原试用二进制；从旧盘复制的 CMake 工程仅作历史留档。签名、校验和发布脚本按项目位置查找新构建。日常构建、改代码和保存进度均使用 D 盘。
- 已在 D 盘从源码编译、打开并检查完整待机窗口；截图在 windows/out/verification/migration/windows-host.png。回环、光标合成、RTX 单/双流编码、三条 HEVC 的 ffprobe 均通过。Git fsck 正常。101 个第三方依赖文件与源副本逐项相符。26 个 iPad 工具启动器与激活脚本已修正；pip 与 pymobiledevice3 均从 D 运行。
- 迁移前已有的 31 个 ZIP 及 4 个校验侧车与旧盘逐字节哈希一致。Build3 与 alpha.4 完整包、内部清单和历史版本散列均经复核。备份内原始路径是归档时的记录。原试用版本和 iPad 构建 4 均保留。迁移后的工具恢复包 windows/out/verification/migration/relocated-tools.zip 以外层目录为解压根，包含已迁移的 venv 启动器和相邻检查点工具。新阶段检查点名以 migrated-d-drive.zip 结尾。
- 本轮没有重签或重装 iPad 客户端。验收时 Windows 面板显示等待 iPad，本次未重新测试真机串流；验收启动的进程已正常关闭。没有在运行的测试命令。

- Windows 试用 ZIP、iPad 未签名 IPA 和散列在 releases/v0.1.0-alpha.4/。iPad 提交 0797b4f，CI 46795725453。验证在 windows/out/verification/perf-build4/，包含 trial.json、双流控制面板 final-host.png、资源 CSV、光标/回环测试与副流 P010 中性值 512 读回结果。首帧色条夹具在此显示布局读黑，本轮端到端逐像素回归尚未验收。构建 3 的实机色彩确认与旧发布包仍在。
- USB 当前为 High-Speed（标称 480 Mb/s）。用户观察 iPad 同步约 120 Hz。Windows 单流发送中位数 172.7 → 115.4 FPS，iPad 内容 60.0 → 59.2 FPS，详见 releases/v0.1.0-alpha.4/STATUS.md。桌面短采样没有控制画面运动。雷电线尚未到货，线材影响与持续 120 FPS 均未验证。

- 最近用量 20:33 UTC+8，五小时剩余 51%，每周剩余 77%。下一步按用户试用反馈在上述 D 盘仓库继续。

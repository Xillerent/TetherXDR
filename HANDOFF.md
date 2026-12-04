# TetherXDR 接力

1. 打开 [最新续作记录](continuation_state.md)，核对 Git 提交、磁盘产物以及正在运行的设备测试。
2. [进度](PROGRESS.md)记录已完成的构建和验证。[版本归档](releases/)保存各个阶段的交付。
3. 工程根目录为 `D:/BaiduNetdiskDownload/Codex/TetherXDR/TetherXDR`。私有远程仓库为 [Xillerent/TetherXDR](https://github.com/Xillerent/TetherXDR)。本地校验过的完整检查点保存在相邻的 `D:/BaiduNetdiskDownload/Codex/TetherXDR/TetherXDR.checkpoints/`。
4. 需要额外检查点时，从仓库根目录运行 `python tools/save_checkpoint.py <英文阶段名>`。ZIP 内有 SHA-256 清单，脚本校验 CRC 并保留旧版本。

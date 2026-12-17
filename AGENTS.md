# TetherXDR 发布规则

- 每个完成的版本必须成对发布 Windows ZIP 与 iPadOS IPA。两端采用 `release-version.json` 中同一个 `versionTag` 和 `buildNumber`。构建后核对 Windows 文件资源、界面版本、IPA 内的版本字段及实际启动版本。
- 最新版以主项目 `releases/<versionTag>/binaries/` 中双端产物齐全并验证通过的最高版本为准。单端测试包可保留在历史版本目录。保留历史版本、ZIP、IPA 和已有校验清单。
- 最新版必须同时提供两个入口。`releases/Open latest Windows.cmd` 启动当前归档版本。`releases/Windows/TetherXDR.exe` 是固定的直接启动路径，发布包内的 UI、驱动、文档和其他随附文件一并放在该目录。
- 每次 Windows 归档后运行主项目的 `windows/scripts/update_release_catalog.ps1`，同步固定运行目录和 `releases/latest.json`。在其他工作树构建时，先将已验证的版本包和校验清单归档到主项目，再运行同步脚本。
- 交付前核对固定目录的可执行文件和 UI 与归档一致，并实际启动检查版本。确认 `latestWindows`、启动器和直接启动路径指向同一版本。固定运行目录是本机生成产物。
- 每完成一个版本，在当轮推送对应源码及必要的 Markdown 说明，使用匹配该源码的版本标签更新 GitHub Releases。Release 同时附上 Windows ZIP、iPadOS IPA 和 SHA-256 校验清单，注明实际验证的场景，再核对线上标签、资产和本地归档。历史测试包和工程产物按原路径保留。

- 从 v1.0.1 Build 70 开始，后续迭代默认递增补丁版本和构建号（下一版 v1.0.4 Build 73），除非用户另有要求。

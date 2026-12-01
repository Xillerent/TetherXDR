# 跨端首次构建

本目录用于首个可编译、可验证的 alpha 版本。设备签名与性能验收状态以仓库根目录的续作记录为准。

- Windows 端在 Windows 11 上通过 MSVC 2022 Release 构建。
- iPad 应用由 [GitHub Actions](https://github.com/Xillerent/TetherXDR/actions/runs/46695530584)生成，包标识 `com.tetherxdr.ipad`，最低 iPadOS 18。下载到本机的 IPA SHA-256 为 `7239a1c47dd1504ac5fb5cda7cda328a66acec02f3d2f384a86c69c5e37cfa06`。
- 本机二进制交付保存在 `binaries/`，原始测试记录保存在 `windows/out/verification/`。

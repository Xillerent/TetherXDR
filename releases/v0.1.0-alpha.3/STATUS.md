# M4 实机交付快照

用户已确认 iPad 第 3 版正常显示颜色。Windows 包来自本轮已与 M4 通过 USB 连接的性能基线主机，采用旧版同步 NVENC 编码器，含 DXGI 独立指针合成；指针单元测试已通过，仍待使用者在实机上单独确认显示效果。版本文件大小和 SHA-256 见 artifacts.json。

- iPad 安装包为未签名 ARM64 IPA，CFBundleVersion=3。Sideloadly 在本机签名安装；项目可分发副本位于 binaries/。
- Windows ZIP 包含 TetherXDR.exe、ui、docs 与已签名 VDD 驱动资源。当前已运行于 2420×1668、双流 HEVC 10-bit、usbmux。原始验收和性能样本在 windows/out/verification/。
- Windows 端尚未实测的 NVENC 注册缓存/双流提交优化单独留在检查点源码与隔离构建中，性能基线包未包含该优化。
- 本轮使用非雷电线材，未测其协商速率或吞吐上限。

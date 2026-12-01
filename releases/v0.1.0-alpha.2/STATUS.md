# 11 英寸 iPad Pro M4 联调

Windows ZIP 在 binaries/；文件大小与 SHA-256 见 artifacts.json。基于此包解压的控制面板已在 Windows 中打开并核验。RTX 4080 经真实 MttVDD 采集、P010 转换和 NVENC 编码，单流、双流主面及色度面各解码 12 帧。测试图样逐帧通过，显示器模式及布局恢复。生产引擎回环验证的帧号依次为 1（首帧）、2（静态 IDR）、3（重连）。
实机 iPad16,3 的 Apple USB 状态查询成功。iPad 端的 Metal 修复构建见 https://github.com/Xillerent/TetherXDR/actions/runs/46701891056 。安装、实机出画及最终状态见 ../../continuation_state.md。

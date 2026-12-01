# TetherXDR 续作入口

2026-12-02 01:30 UTC+8。工程 E:/Antigravity/TetherXDR。唯一目标为用户确认的 11 英寸 iPad Pro M4，实机 iPad16,3 / iPadOS 27.0。私有仓库 Xillerent/TetherXDR，当前已推 iPad 代码 ee51c5713fc86f41a8532de628e62a228ba67638。
- 主机新 ZIP 已打包、校验并解压。文件 releases/v0.1.0-alpha.2/binaries/TetherXDR-Windows-x64-v0.1.0-alpha.2.zip；SHA256 3839ed937fc155c4ed2dfe925008982c15aa1fe8d069c36ed8d051467747f029。运行程序 windows/out/portable-alpha2/TetherXDR.exe（PID 39364），日志同目录 tetherxdr.log。等待 USB 客户端。
- 已通过：生产 TetherEngine + 非主 MttVDD + RTX 4080 双流 + 回环接收器；正常首帧 1、静态请求 IDR 2、重连首帧 3，主/色度 Main10 2420×1668 / 2420×3336。实物 Apple USB 62078 只读检验、DeviceClass=iPad/ProductType=iPad16,3。SO_RCVTIMEO=0，发送 1000ms。依据 windows/out/verification/{host-stream,usb-real,transport-real}/。
- VDD 测试独立应用 WM_PAINT 动态色标，单/双流各 12 帧已采集编码，测试前后两块屏幕布局相同；ffmpeg 分项结果在 windows/out/verification/vdd-real/ffverify-*.log。检查该目录后再声明验收。
- iPad Metal 首帧重试和实际 presentedTime 计时的 Actions 46701891056 正排队，Windows 机没有 Xcode。辅助查询 python windows/out/private_build.py status ee51c5713fc86f41a8532de628e62a228ba67638；构建成功后 download 46701891056 <归档IPA目标路径>。旧版已验 IPA 在 releases/v0.1.0-alpha/binaries/，签名工具已选中此旧版，用户自行处理 Apple 账户；仍待用户确认安装/运行、实际出画、笔、长时间 120Hz、HDR、音频。
- 未完成：检查新版 Windows 实窗截图、执行最终构建测试和源代码本地保存/推送；取得并检验新 IPA，补齐新版产物清单。Sideloadly 45548，AppleMobileDeviceProcess 34840。实机业务端口最近曾返回 3（尚未监听）。最近用量 01:29 五小时剩余16%、每周40%。最近已校验完整备份 E:/Antigravity/TetherXDR.checkpoints/20261202-012318-855171-metal-ci-and-vdd-pattern.zip。所有旧版实测、IPA/ZIP 和备份保留。
01:30 UTC+8 已达到高频保存阈值，五小时剩余10%、每周39%。主机发布包实窗已打开，尚需取得完整无其他窗口遮挡的实窗图；三路 HEVC 均已由 ffmpeg 实际解码 12 帧。

01:33 UTC+8 小检查点：全量 Windows Release 构建/verify_windows 已通过；三条 12 帧流逐帧解码，色度上半 Cb 和下半 Cr 标记也通过，前后布局一致。已检查完整窗口原始 PNG windows/out/verification/control-panel-m4.png（1044×772，108382 B），屏上为 USB 已接入、等待 iPad 客户端；新版包在 releases/v0.1.0-alpha.2/binaries/，最终 286877 B，SHA256 374300565adf990010c0c29ce11279f34f1fb90c7606c8d0d6c58b4fbb5cdce6。运行 PID 已更新为 37096。用户已在 iPad 看见开发者信任提示，已说明本机信任路径，等待用户打开应用。01:30 用量读数 10% / 39%，启用频繁保存。最新磁盘备份见 E:/Antigravity/TetherXDR.checkpoints/。

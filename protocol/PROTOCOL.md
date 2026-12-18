# TetherXDR 二进制通信协议规范 (`TXDR v1`)

本协议由 Windows 端（[tetherxdr_protocol.h](tetherxdr_protocol.h)）与 iPadOS 端（Swift 端镜像结构体）严格对齐，主串流包字段采用 **小端序（Little-Endian）** 与 **1 字节紧凑对齐（`#pragma pack(1)`）**。

## 1. 通用包头（32 字节）
| 偏移 | 类型 | 字段 | 说明 |
| :--- | :--- | :--- | :--- |
| `0` | `uint32` | `magic` | 固定魔数 `0x52445854`（ASCII `"TXDR"`） |
| `4` | `uint16` | `version` | 当前协议版本 `0x0001` |
| `6` | `uint16` | `type` | 包类型（握手、配置、视频、音频、笔、触控、统计、电源状态） |
| `8` | `uint32` | `flags` | 通用标志位 |
| `12` | `uint32` | `payload_size` | 紧随包头之后的载荷字节数 |
| `16` | `uint64` | `seq_id` | 单调递增包序号 |
| `24` | `uint64` | `timestamp_us` | 发送方单调时钟微秒时间戳（用于分项延迟计算） |

### WebRTC 画质请求（`HelloReq` 可选扩展）

WebRTC 客户端可在原 80 字节握手后追加 6 字节，依次为小端 `uint16` 视频宽度、高度和最高帧率。宽高同时为 0 时沿用当前路径的自动分辨率，同时为 `0xffff` 时使用握手中报告的原生分辨率，帧率为 0 时使用自动帧率。固定分辨率为 960×540、1280×720 和 1920×1080，帧率可选 30、60、90、120 FPS。

尾部可再追加小端 `uint16` 色彩档位。0 或缺省为平衡，1 为细节优先，2 为最高细节。颜色字段后可追加小端 `uint16` 目标视频码率，单位 Mbps。1 至 40 为自定义目标，0、超范围值或缺省沿用当前路径的自动码率。自定义目标用于实际选中的直连或中继链路。主机根据客户端刷新率、H.264 协商和虚拟显示支持限制输出，并在 `HelloAck` 返回实际配置及目标码率。USB 和普通无线沿用各自的画质设置。

WebRTC 直连会在应答端接受 [RTP Playout Delay 扩展](https://webrtc.googlesource.com/src/+/main/docs/native-code/rtp-hdrext/playout-delay/README.md) 时，请求 10–30 ms 视频播放缓冲。能为立即播放的视频帧补充 Metal 呈现时间戳的客户端可在 `HelloReq.capability_flags` 设置 bit 6，主机收到后改用 0–30 ms。

## 4. 可选链路与输出诊断扩展 (`LinkDiagnostics`, 0x0051)
Windows 主机每秒发送一次至少 32 字节诊断载荷。前 32 字节维持既有布局；新主机追加 4 字节 canonical verdict（状态 1=限制、2=完全、0=证据不足，后接保留字节和 16 位原因位图）。旧 iPad 仍可解析 32 字节前缀；新 iPad 在收到 36 字节时直接显示主机 verdict，不再本地重算。接收端必须允许未知包类型被忽略；旧端可以继续工作，只是不显示此诊断。前缀字段依次为：传输通道、协商速率状态（0 未知、1 精确档位、2 仅下限）、线材物理能力是否已识别、编码器、流宽高、配置刷新 cadence、色彩空间、色度模式、目标编码码率、该秒应用层压缩码流实测 goodput、协商速率（Mbps）、线材能力速率（Mbps）和主机实际发送帧率。原因位按位 0..7 对应分辨率、刷新率、主机 FPS、iPad 已呈现 FPS、10-bit 解码、P3/宽色域元数据、双流 4:4:4 呈现和协商链路速率低于目标编码码率。

`target_bitrate_kbps` 是编码器目标，`measured_payload_kbps` 是发送窗口内压缩视频载荷字节数折算，不是 USB/NIC 物理链路速度。USB 协商值仅在 Windows 对端设备和 Hub 端口能唯一匹配时报告；SuperSpeedPlus-or-higher 使用 10,000 Mbps 下限标记，Windows EX_V2 标志无法在 10/20 Gb/s 档之间区分。Wired NIC 速率取已连接 TCP 路径对应接口的 `GetIfEntry2.TransmitLinkSpeed`，代表本机网络接口驱动报告值。线材额定能力不从 USB 或 NIC 读数推断。`refresh_hz` 是配置 cadence；`host_output_fps` 与客户端呈现 FPS 分别实测，两者不应相互替代。

44 字节诊断载荷可在偏移 36 追加小端 `uint32` 往返微秒，0 表示暂无有效 Ping/Pong 样本。偏移 40 为小端 `uint32` 无线 TCP 下行字节重传比例（百万分比），`0xffffffff` 表示暂无有效窗口，0 表示该窗口有发送且没有重传。该比例根据主机 TCP 计数器求差，适用于无线直连和应用中继的主机端 TCP 连接。

`ClientStats` 在构建 7 中为 41 字节。前 28 字节与构建 6 一致，末尾依次追加显示回调 Hz、完整解码帧率和 Metal 提交帧率（均为小端 Float32），以及低电量模式标志（UInt8）。构建 8 可再追加 4 字节小端 UInt32 `mean_wait_us`，表示 HUD 最近统计窗口中已提交视频从解码完成入队到开始渲染的平均等待微秒数。缺少追加字段时主机省略对应诊断值；新主机仍接受旧端 24 字节前缀，旧载荷没有实际解码缓冲尺寸。主机为唯一 verdict 判定源：已知的低分辨率/刷新/帧率/格式或明确不足的精确链路速率优先显示“限制输出”，即使旧端缺少新 metadata；无已知限制但测量证据不全时显示“证据不足”。“完全输出”要求流与已呈现解码缓冲区尺寸匹配 iPad 原生分辨率、配置 120Hz、主机实际输出 FPS 和 iPad 已呈现内容帧率均至少 114 FPS、10-bit 解码、实际解码缓冲区 P3/HDR 宽色域 metadata 及在 Metal drawable 呈现回调确认的完整双流 4:4:4。物理线材能力未知不影响 verdict。这个结果止于 drawable 呈现，不能证明面板物理扫描/色准。

WebRTC 客户端可将 `ClientStats.render_us` 用于报告当前窗口内，解码帧交付 iPad 渲染器至 Metal drawable 呈现的平均微秒数。0 表示当前窗口缺少样本。

WebRTC `ClientStats` 可在偏移 45 追加 16 字节网络反馈，依次为往返时间（微秒）、视频包丢失比例（百万分比）、实收视频载荷（kbps）和接收抖动缓冲耗时（微秒），均为 UInt32。丢包未知用 `0xffffffff`，其余未提供值用 0。`LinkDiagnostics` 可在偏移 44 追加适配状态与实际发送帧率上限（各 UInt8），随后为两字节保留区。状态 0 表示未提供，1 探测，2 稳定，3 拥塞降档，4 恢复升档，5 等待反馈。较旧的主机和客户端可继续读取原有前缀。

### 可选后台通知 (`ClientBackground`, 0x0053)
iPad 在进入后台时发送空载荷通知，然后结束该连接的发送侧。支持该通知的主机停止取帧、编码及音频，并保留已建立的显示布局。USB 模式在原 usbmuxd 设备仍连接时保留布局。有线网卡、无线直连和跨网中继在收到通知后允许 60 秒后台恢复。保留的显示路径仅在当前 Windows 桌面生效，主机持久保存的开机拓扑仍为断开。iPad 回前台时新建 TCP 连接并握手，由主机发送新的关键帧。旧主机可以忽略此包，按原逻辑处理断线。

### 可选输入复位 (`InputReset`, 0x0032)
iPad 的“恢复笔和触控”操作在清理本地触点后发送空载荷输入复位。主机仅在本次连接已建立输入目标时重建 Windows 笔和触控设备，显示和视频管线继续运行。旧版主机可忽略该命令。

### 可选桌面捕获状态 (`DesktopCapturePaused`, 0x0059)

主机离开应用桌面时发送单字节 1，暂停画面采集与远程输入，并继续维持连接。回到应用桌面并重新发送视频后，主机发送单字节 0。客户端用来显示本机操作提示，并恢复输入。旧版客户端忽略该包。

### 可选虚拟键盘映射 (`InputKeyboard`, 0x0033)

`HelloAckPayload.reserved0` 位 1 表示主机支持虚拟键盘。该扩展的载荷为有序的 USB HID Keyboard/Keypad（0x07 页）用法字节列表，表示当前所有按住的 ANSI 87 键。每个用法最多出现一次，空载荷代表全部松开。组合键先列修饰键，再列普通键。主机先逆序释放离开的按键，再按载荷顺序压下新按键，保持共有按键持续按下；同一状态重发不会再次触发按键。iPad 按住时每 500 毫秒重发一次，主机两秒未收到状态时释放虚拟按键。连接中断、后台、锁屏和输入复位也解除按住状态。键盘、笔和触控走同一有序会话。

### 可选屏幕切换与镜像（0x0034–0x0037）

`HelloAckPayload.reserved0` 位 2 表示主机支持会话内的屏幕切换。iPad 发送空载荷 `DisplayTargetsRequest` 后，Windows 返回 `DisplayTargets`，2 字节屏幕计数后紧接最多 32 条 137 字节屏幕记录。每条记录为 32 字节会话内标识、96 字节屏幕名称（均为以零结尾的 UTF-8）、宽度、高度、当前 DPI 百分比、刷新率（均为 16 位），以及 1 字节标记（位 0 主屏幕，位 1 HDR）。

`SelectDisplayTarget` 为 42 字节，依次是 32 位非零请求号、32 字节目标标识、16 位编码宽度、高度及 DPI 百分比。目标标识留空时返回 XDR 扩展屏。宽高同时为零时采用所选屏幕当前分辨率，DPI 为零时采用所选屏幕当前缩放。镜像目标只影响当前会话的画面和输入映射，Windows 显示模式与桌面 DPI 保持原样。

`DisplayTargetStatus` 为 47 字节，回报请求号、32 字节当前目标标识、源宽高、编码宽高和实际 DPI 百分比（共五个 16 位值），末尾状态为 0 已生效、1 目标或参数不可用、2 初始化失败、3 正在切换。请求号为零表示主机报告当前状态。iPad 镜像时按源宽高比显示，并在同一画幅内归一化笔和触控。

物理屏幕选择只在当前传输会话有效。Windows 在收到新会话的 `HelloReq` 时回到 XDR 扩展屏，包括保留虚拟显示的后台恢复。iPad 用户主动恢复扩展屏时，可以在 `HelloReq` 紧接着发送空目标标识、默认宽高和 DPI 的 `SelectDisplayTarget`，无需等 `HelloAck`。此恢复请求使用请求号 `0xFFFFFFFF`，Windows 仍以显示管线准备就绪后的状态作为生效确认。

### 可选外接鼠标（0x003A）

主机在 `HelloAckPayload.reserved0` 的位 4 宣告支持，位 5 表示支持无移动按键快照。iPad 发送两个小端 Float32（视频区域内 0 到 1 的绝对横纵坐标）及一个 UInt8 按键快照（位 0 左键、位 1 右键、位 2 中键、位 3/4 分别为 X1/X2）。主机将坐标映射到当前串流显示器。若两个坐标均为 NaN，主机只改变按键状态并保留系统光标位置；只有位 5 已宣告时客户端才使用此格式。其他非有限坐标无效。该包在 WebRTC 和有线传输中均可用。断开、锁屏、输入复位或切换显示目标时释放模拟按键。

### Windows 系统光标

HelloAck 包头 flags 位 3 表示支持 0x0041。客户端在已认证的输入会话中用一个字节选择光标显示方式。0 恢复自动行为，1 保留 Windows 原生光标，2 由 iPadOS 显示本机指针。重置输入和断开后恢复自动行为。

Windows 通过视频传送当前桌面的系统光标。HelloAck 包头 flags 位 0/1/2 分别宣告支持相对移动、持续鼠标模式和鼠标居中。0x003B 为相对移动，0x003C 为鼠标模式开关，0x003D 为滚轮。客户端在鼠标模式开启时可发送空载荷 0x003E。主机释放由软件保持的按键，将真实指针移至当前采集屏中心，以 0x003F 返回单字节状态。0 成功，1 当前不可用，2 移动失败，3 已居中但系统光标仍不可见。旧主机不支持时客户端禁用该按钮。此操作不重建笔或触控设备。

### 独立 USB 服务

串流端口发现使用 27423，查询为 ASCII TXDRPORT 后跟字节 1，响应为 TXDP、1、0 和网络字节序的 16 位串流端口。0x0003 ConfigUpdate 保留给旧版本，不用作新功能协商。

“文件”扩展和前台同步分别监听 iPad 本地回环 TCP 27425 和 27426。Windows 仅通过 Apple USB 多路复用服务连接，双向随机挑战采用 HMAC-SHA256。Windows 发送 32 字节随机数 H，iPad 返回 32 字节随机数 P 和 MAC(1 || H || P)，Windows 回送 MAC(2 || H || P)。前缀均为单字节，密钥为配对码大写 ASCII。传输依赖物理 USB 信道隔离，不提供额外载荷加密。

每条请求或响应含 4 字节大端 JSON 长度、UTF-8 JSON 和 bytes 字段指定的二进制数据。单块上限 1 MiB。list/stat/read/write/mkdir 只操作用户明确授权的相对路径，拒绝路径跳转、重解析点和只读写入。写入使用原始版本、连续偏移、总长度和最终标记，末块完成后再原子替换。同步仅处理指定目录，不提供远程删除。

### 可选设备键盘文本（0x0038–0x0039）

`HelloAckPayload.reserved0` 位 3 表示主机支持 `InputText`。载荷为 1–4096 字节 UTF-8，应在输入法完成组字之后发送。Windows 将文字作为 Unicode 键盘输入提交给当前聚焦窗口。9 字节 `InputTextResult` 回报原请求的 64 位包序号和 8 位状态（0 表示 Windows 接受了输入事件，1 表示未完全接受）。发送失败、连接中断或确认超时时，iPad 保留草稿供用户核对。

### 可选 ZBrush Ctrl+Pencil 遮罩 (`PenEventPayload.reserved`)
`PenEventPayload` 保持 40 字节。`reserved` 的位 0 表示此 Pencil 事件采样到 iPad 实体键盘 Control 正按下；位 1 表示用户启用了 ZBrush 遮罩兼容模式。Windows 仅在启用模式、前台进程为 `ZBrush.exe`、笔落点位于其客户区且 Control 在 iPad 或 Windows 键盘上按下时，为该次笔划发送 Ctrl+鼠标左键拖动。该模式的笔划若离开 ZBrush 窗口、失焦、取消、输入复位或断连，会取消拖动并重试释放左键/兼容 Control。其他应用和未启用状态继续使用原生合成 `PT_PEN` 路径（包括压力/倾斜）；不会向 Photoshop 注入该兼容鼠标/键盘输入。旧客户端将保留字段置零，保持原行为。

全局 Apple Pencil 压力强度使用 `reserved` 位 17..25（掩码 `0x03FE0000`）。ZBrush 专属压力强度使用位 8..16（掩码 `0x0001FF00`）。两个字段都表示 50..300 的直接百分比，值为 0、100、超出范围或旧客户端未填写时按 100% 处理。Windows 在起笔时读取全局比例，对所有原生 `PT_PEN` 笔画生效。前台和命中窗口均为 ZBrush 时，再乘以 ZBrush 专属比例。比例在接触期间固定，将最终压力限制在 `[0,1]`。离开所命中的 ZBrush 窗口或焦点时取消该笔画。位 0/1 的 Ctrl 和遮罩语义保持兼容，载荷仍为 40 字节。

### 可选手动断开 (`HostDisconnectReq`, `0x0054` / `HostDisconnectAck`, `0x0055`)
iPad 用户主动断开时发送空载荷 `HostDisconnectReq`。主机停止视频和音频采集、复位合成笔/触控指针、恢复本次会话由 TetherXDR 修改的显示设置，并仅从 Windows 显示拓扑中移除 MttVDD 虚拟输出。主机确认该输出已不再附加后发送 4 字节小端 `HostDisconnectAckPayload`：`status` 为 `0` 表示已移除，`1` 表示移除或设置恢复失败；后 2 字节保留并置零。然后主机关闭 TCP 会话。`HelloAckPayload.reserved0` 位 0 表示主机支持此扩展。iPad 应在收到状态后更新界面；超时/断线只能显示结果未确认。手动断开后的显式重连由 iPad 重新打开 TCP 监听器触发；旧主机忽略请求时，iPad 仍应停止监听以避免自动重连。

## 2. 毫秒级分项延迟计算原理
每 500ms 主机向 iPad 发送 `Ping(host_send_us)`，iPad 回复 `Pong(host_send_us, client_recv_us, client_send_us)`：
- 往返延迟 `RTT = (host_recv_us - host_send_us) - (client_send_us - client_recv_us)`
- 跨端时钟偏移估计：`clock_offset = client_recv_us - (host_send_us + RTT / 2)`
- 当视频帧抵达 iPad 时，iPad 直接从 `VideoFrameMeta` 读取主机侧 `capture_us`、`convert_us`、`encode_us`，结合本地 `recv_us - send_qpc_us - clock_offset` 算出精确传输延迟 `transfer_us`，再叠加本机 VideoToolbox `decode_us` 与 Metal `render_us`，即可在 HUD 实时显示每一段耗时。

## 3. 双流纯硬解 4:4:4 帧配对规则
在 `DualHw444` 模式下，单帧画面由两个共享相同 `frame_id` 的 `VideoFrame` 包组成：
1. `chroma_mode = DualHw444BaseY (1)`：`2420 × 1668` 10-bit P010（全分辨率 `Y` + 标准 4:2:0 回退 `UV`），`flags` 不置 `kVideoFlagPairEnd`。
2. `chroma_mode = DualHw444ChromaUV (2)`：`2420 × 3336` 10-bit P010（上半 `2420 × 1668` 亮度平面为全分辨率 `Cb`，下半为全分辨率 `Cr`），`flags` 置位 `kVideoFlagPairEnd`。
3. iPad 端双路 `VTDecompressionSession` 并行硬件解码，拿到同一 `frame_id` 的两张 `CVPixelBuffer` 后，通过 `CVMetalTextureCache` 零拷贝送入单次 Metal Fragment Shader 合成真 4:4:4 10-bit Display P3 / HDR10 输出。

## 4. 无线会话

无线直连由 iPad 发起 TCP 到 Windows 的 `27421`。中继模式下两端连接同一台可访问的 TCP 中继（默认 `27422`），分别发送 `TXR1 HOST <room>\n` 或 `TXR1 IPAD <room>\n` 并等待 `OK\n`。`room` 是 `HMAC-SHA256(key, "TetherXDR W1 relay room")` 前 16 字节的小写十六进制文本。

直连和中继使用同一套相互认证。配对密钥为随机 32 字节。iPad 发送 `TXW1 || C`，Windows 回复 `TXW1 || H || hostProof`，最后 iPad 发送 `iPadProof`。`C` 与 `H` 各为每次会话随机生成的 32 字节。两个证明分别是对 ASCII `TetherXDR W1 host proof` 或 `TetherXDR W1 iPad proof` 拼接 `C || H` 后的 HMAC-SHA256。两个 AES-256-GCM 方向密钥分别用 `TetherXDR W1 host to iPad` 和 `TetherXDR W1 iPad to host` 作标签，以同样方式派生。

认证后每个完整 TXDR 包放入一条加密记录。记录由 4 字节小端密文与认证标签总长度、密文、16 字节认证标签组成。长度字段纳入附加认证数据。每方向的 GCM nonce 为 4 个零字节拼接从零开始递增的 8 字节小端序号。`HelloAck` 和 `LinkDiagnostics` 使用通道值 `3` 和 `4`，分别表示无线直连与中继。

`WirelessProfile` (`0x0056`) 在无线已配对会话内传输，载荷是四个小端 `uint16`，顺序为宽、高、目标 FPS 和视频目标 Mbps。无线客户端在 `HelloReq` 之前发送初始画质。可选分辨率为 1920×1080、2560×1440，以及与同一会话 `HelloReq` 完全一致的 iPad 原生分辨率。帧率为 30、60、90、120，目标码率范围为 3–80 Mbps。切换后的 `HelloAck` 回报主机的实际配置。

`WirelessPairingReq` (`0x0057`) 与 `WirelessPairingInfo` (`0x0058`) 只在 USB usbmuxd 会话中使用。响应依次为 64 字节十六进制密钥、16 字节 IPv4 地址字段和 260 字节中继地址字段。地址字段用零填充。Windows 未启用无线时响应全零。

# TetherXDR 二进制通信协议规范 (`TXDR v1`)

本协议由 Windows 端（[tetherxdr_protocol.h](tetherxdr_protocol.h)）与 iPadOS 端（Swift 端镜像结构体）严格对齐，全部字段采用 **小端序（Little-Endian）** 与 **1 字节紧凑对齐（`#pragma pack(1)`）**。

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

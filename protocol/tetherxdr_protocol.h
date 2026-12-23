#pragma once

#include <cstdint>
#include <cstddef>

namespace tetherxdr {

static constexpr uint32_t kProtocolMagic   = 0x52445854u; // "TXDR" little-endian
static constexpr uint16_t kProtocolVersion = 0x0001u;
static constexpr uint16_t kDefaultTcpPort  = 27420u;      // Fixed iPad local listener port for usbmuxd & wired TCP
static constexpr uint16_t kDefaultUdpPort  = 27421u;      // Optional direct wired NIC UDP port
static constexpr uint16_t kWirelessTcpPort = 27421u;
static constexpr uint16_t kRelayTcpPort = 27422u;
static constexpr uint32_t kCapabilityWebRtcImmediatePlayout = 1u << 6;

enum class PacketType : uint16_t {
    HelloReq      = 0x0001, // Client -> Host
    HelloAck      = 0x0002, // Host -> Client
    ConfigUpdate  = 0x0003, // Bidirectional live parameter switch
    Ping          = 0x0004, // Host -> Client clock sync / RTT
    Pong          = 0x0005, // Client -> Host clock sync reply

    VideoFrame    = 0x0010, // Host -> Client encoded frame (HEVC/AV1)
    KeyframeReq   = 0x0011, // Client -> Host request immediate IDR

    AudioPacket   = 0x0020, // Host -> Client 48kHz PCM / Opus
    AudioPreference = 0x0021, // One byte, 0/1: client requests PCM, host reports the effective state.

    InputPen      = 0x0030, // Client -> Host Apple Pencil Pro 240Hz event
    InputTouch    = 0x0031, // Client -> Host multi-touch batch
    InputReset    = 0x0032, // Client -> Host empty packet to recreate pen/touch devices
    InputKeyboard = 0x0033, // Client -> Host ordered HELD keyboard HID usages, empty releases all
    DisplayTargetsRequest = 0x0034,
    DisplayTargets = 0x0035,
    SelectDisplayTarget = 0x0036,
    DisplayTargetStatus = 0x0037,
    InputText = 0x0038,
    InputTextResult = 0x0039,
    InputMouse = 0x003A, // Client -> Host normalized absolute position and held mouse buttons
    InputMouseRelative = 0x003B, // Client -> Host signed relative movement, no button change
    InputMouseMode = 0x003C, // Client -> Host, one byte: persistent captured cursor mode
    InputMouseRecenter = 0x003E, // empty, authenticated active input session only
    MouseRecenterStatus = 0x003F, // uint8: ok, unavailable, failed, suppressed
    InputMouseWheel = 0x003D, // Client -> Host signed wheel delta (120 per notch)

    CursorPresentation = 0x0041, // uint8: 0 automatic, 1 Windows, 2 iPadOS
    ClientStats   = 0x0040, // Client -> Host decode/render telemetry
    SetupStatus   = 0x0052, // Optional host startup failure, retried on this connection
    ClientBackground = 0x0053, // Client -> Host, empty payload before iPadOS suspends the app
    HostDisconnectReq = 0x0054, // Client -> Host, empty payload; explicitly remove this session's VDD output
    HostDisconnectAck = 0x0055, // Host -> Client, HostDisconnectAckPayload
    WirelessProfile = 0x0056, // Paired iPad -> Host, WirelessProfilePayload
    WirelessPairingReq = 0x0057, // USB only, empty
    WirelessPairingInfo = 0x0058, // USB only, WirelessPairingInfoPayload
    WiredBitrate = 0x005A, // iPad -> host, only on negotiated wired sessions
    DesktopCapturePaused = 0x0059, // Host -> Client, one byte: 1 paused, 0 restored
    DisplayState  = 0x0050, // Host -> Client active/sleep/idle-OLED state
    LinkDiagnostics = 0x0051, // Optional v1 extension; older peers may ignore
};

enum class VideoCodec : uint8_t {
    Hevc8Bit  = 1,
    Hevc10Bit = 2,
    Av110Bit  = 3,
    H264      = 4,
};

enum class ChromaMode : uint8_t {
    Yuv420            = 0, // Standard single-stream 4:2:0 (fastest, lowest latency)
    DualHw444BaseY    = 1, // Plane 0 of Dual-Stream HW 4:4:4 (full-res Y + 4:2:0 fallback UV)
    DualHw444ChromaUV = 2, // Plane 1 of Dual-Stream HW 4:4:4 (stacked full-res Cb + Cr in Y plane)
    SingleStream444   = 3, // Experimental single-stream HEVC 4:4:4
};

enum class ColorSpace : uint8_t {
    SrgbRec709    = 0,
    DisplayP3Sdr  = 1,
    Bt2020PqHdr10 = 2,
};

enum class TransportMode : uint8_t {
    Auto       = 0, // Prefer direct wired NIC, fallback to usbmuxd USB tunnel
    UsbMuxOnly = 1, // Force usbmuxd (127.0.0.1:27015)
    WiredNic   = 2, // Force direct wired Ethernet / Thunderbolt Bridge IP
};

enum class ActiveTransport : uint8_t {
    None = 0, Usb = 1, WiredNic = 2, WirelessDirect = 3, WirelessRelay = 4,
    WebRtcDirect = 5, WebRtcRelay = 6, WebRtcUnknown = 7,
};

enum VideoFrameFlags : uint8_t {
    kVideoFlagKeyframe   = 1u << 0,
    kVideoFlagHasConfig  = 1u << 1, // Contains VPS/SPS/PPS
    kVideoFlagFullRange  = 1u << 2,
    kVideoFlagPairEnd    = 1u << 3, // Marks the final plane of a frame_id (ready to present)
};

enum class DisplayPowerState : uint8_t {
    Active          = 0,
    PcLockedOrSleep = 1,
    IdleOledBlack   = 2,
    Disconnecting   = 3,
};

static constexpr uint8_t kHelloAckFlagHostDisconnect = 1u << 0; // HelloAckPayload.reserved0
static constexpr uint8_t kHelloAckFlagVirtualKeyboard = 1u << 1;
static constexpr uint8_t kHelloAckFlagDisplayTargets = 1u << 2;
static constexpr uint8_t kHelloAckFlagInputText = 1u << 3;
static constexpr uint8_t kHelloAckFlagMouse = 1u << 4;
static constexpr uint8_t kHelloAckFlagMouseButtonOnly = 1u << 5; // InputMouse accepts NaN/NaN coordinates to preserve cursor position
static constexpr uint8_t kHelloAckFlagPcmPreference = 1u << 6; // Host accepts live audio opt-in. Legacy clients never opt in.
static constexpr uint8_t kHelloAckFlagMouseSideButtons = 1u << 7;
static constexpr uint32_t kHelloAckHeaderFlagWiredBitrate = 1u << 31;
static constexpr uint32_t kHelloAckHeaderFlagMouseRelative = 1u << 0;
static constexpr uint32_t kHelloAckHeaderFlagMouseRecenter = 1u << 2;
static constexpr uint32_t kHelloAckHeaderFlagCursorPresentation = 1u << 3;
static constexpr uint32_t kHelloAckHeaderFlagMouseMode = 1u << 1;
static constexpr size_t kMaxDisplayTargets = 32;
static constexpr size_t kMaxInputTextBytes = 4096;
static constexpr size_t kVirtualKeyboardKeyCount = 87;

enum class PenEventState : uint16_t {
    Hover  = 0,
    Down   = 1,
    Move   = 2,
    Up     = 3,
    Cancel = 4,
    Leave  = 5,
};

enum PenButtonFlags : uint16_t {
    kPenFlagBarrel    = 1u << 0,
    kPenFlagEraser    = 1u << 1,
    kPenFlagSqueeze   = 1u << 2,
    kPenFlagDoubleTap = 1u << 3,
};

enum PenModifierFlags : uint32_t {
    kPenModifierCtrl = 1u << 0, // iPad physical keyboard Control held for this Pencil event
    kPenModifierZBrushMaskEnabled = 1u << 1, // User enabled the ZBrush Ctrl+Pencil compatibility path
};

static constexpr uint32_t kPenPressureStrengthShift = 8u;
static constexpr uint32_t kPenPressureStrengthMask = 0x0001FF00u; // Bits 8..16, unsigned percent
static constexpr uint16_t kPenPressureStrengthDefault = 100u;
static constexpr uint16_t kPenPressureStrengthMin = 50u;
static constexpr uint16_t kPenPressureStrengthMax = 300u;
// Global Pencil gain occupies a separate reserved range from ZBrush tuning.
static constexpr uint32_t kPenGlobalPressureStrengthShift = 17u;
static constexpr uint32_t kPenGlobalPressureStrengthMask = 0x03FE0000u; // Bits 17..25
static constexpr uint16_t kPenGlobalPressureStrengthDefault = 100u;
static constexpr uint16_t kPenGlobalPressureStrengthMin = 50u;
static constexpr uint16_t kPenGlobalPressureStrengthMax = 300u;

constexpr uint16_t DecodePenPressureStrengthPercent(uint32_t reserved) {
    const uint32_t value = (reserved & kPenPressureStrengthMask) >> kPenPressureStrengthShift;
    return value == 0 || value == kPenPressureStrengthDefault ||
           value < kPenPressureStrengthMin || value > kPenPressureStrengthMax
        ? kPenPressureStrengthDefault : static_cast<uint16_t>(value);
}

constexpr uint16_t DecodePenGlobalPressureStrengthPercent(uint32_t reserved) {
    const uint32_t value = (reserved & kPenGlobalPressureStrengthMask) >> kPenGlobalPressureStrengthShift;
    return value == 0 || value == kPenGlobalPressureStrengthDefault ||
           value < kPenGlobalPressureStrengthMin || value > kPenGlobalPressureStrengthMax
        ? kPenGlobalPressureStrengthDefault : static_cast<uint16_t>(value);
}

enum ClientOutputFlags : uint16_t {
    kClientOutputDecoded10Bit = 1u << 0, // Presented decoded pixel buffer uses 10-bit format
    kClientOutputP3Metadata   = 1u << 1, // Presented pixel buffer carries P3/PQ wide-gamut primaries
    kClientOutputChroma444    = 1u << 2, // Presented shader used the paired dual-stream chroma plane
};

enum class OutputVerdictState : uint8_t { Insufficient = 0, Limited = 1, Full = 2 };
enum OutputVerdictReason : uint16_t {
    kVerdictResolution = 1u << 0,
    kVerdictRefresh    = 1u << 1,
    kVerdictHostFps    = 1u << 2,
    kVerdictClientFps  = 1u << 3,
    kVerdictBitDepth   = 1u << 4,
    kVerdictGamut      = 1u << 5,
    kVerdictChroma     = 1u << 6,
    kVerdictLinkRate   = 1u << 7,
};

enum class PenActionCode : uint32_t {
    None        = 0,
    ToggleEraser = 1,
    RightClick  = 2,
    Undo        = 3,
    Eyedropper  = 4,
    Redo        = 5,
};

#pragma pack(push, 1)

struct PacketHeader {
    uint32_t magic;        // kProtocolMagic
    uint16_t version;      // kProtocolVersion
    uint16_t type;         // PacketType
    uint32_t flags;        // General flags
    uint32_t payload_size; // Payload byte count after this 32-byte header
    uint64_t seq_id;       // Monotonic packet sequence ID
    uint64_t timestamp_us; // Sender monotonic timestamp (microseconds)
};
static_assert(sizeof(PacketHeader) == 32, "PacketHeader must be 32 bytes");

struct HelloReqPayload {
    uint16_t native_width;       // 2420
    uint16_t native_height;      // 1668
    uint16_t max_refresh_hz;     // 120
    uint16_t scale_x100;         // 200 (2.0x)
    // bits 0..5: HEVC10, AV1_10, DUAL_444, EDR_HDR, PENCIL_PRO, AUDIO_PCM.
    // bit 6: the WebRTC renderer supports immediate playout.
    uint32_t capability_flags;
    uint32_t edr_headroom_x100;  // e.g. 160 = 1.6x or 1600 nits hint
    char     device_name[64];    // UTF-8 e.g. "iPad Pro 11 (M4)"
};
static_assert(sizeof(HelloReqPayload) == 80, "HelloReqPayload must be 80 bytes");

// Optional HelloReq tail for WebRTC only. Zero selects the automatic value.
// A width and height of 0xffff requests the native dimensions from HelloReq.
struct WebRtcQualityPayload {
    uint16_t width;
    uint16_t height;
    uint16_t fps;
    uint16_t color_quality; // Optional. 0 = balanced, 1 = detail, 2 = max detail.
    uint16_t target_bitrate_mbps; // Optional. 0 = automatic, 1...200 = manual.
};
static_assert(sizeof(WebRtcQualityPayload) == 10, "WebRtcQualityPayload must be 10 bytes");

struct HelloAckPayload {
    uint16_t stream_width;
    uint16_t stream_height;
    uint16_t refresh_hz;
    uint8_t  codec;              // VideoCodec
    uint8_t  chroma_mode;        // 0=420, 1=Dual444, 3=Single444
    uint8_t  color_space;        // ColorSpace
    uint8_t  audio_enabled;      // 0 or 1
    uint8_t  transport_active;   // ActiveTransport
    uint8_t  reserved0;
    uint32_t target_bitrate_kbps;
    uint64_t host_time_us;       // Host monotonic baseline for clock sync
};
static_assert(sizeof(HelloAckPayload) == 24, "HelloAckPayload must be 24 bytes");

struct DisplayTargetsHeader {
    uint16_t count;
};

struct DisplayTargetEntry {
    char id[32];             // Connection-local device identifier, UTF-8
    char name[96];           // Friendly display name, UTF-8
    uint16_t width;
    uint16_t height;
    uint16_t scale;          // Windows DPI percentage
    uint16_t refresh_hz;
    uint8_t flags;           // bit 0: primary, bit 1: HDR
};
static_assert(sizeof(DisplayTargetEntry) == 137);

struct SelectDisplayTargetPayload {
    uint32_t request_id;
    char id[32];             // Empty selects the XDR virtual display
    uint16_t output_width;   // Zero with output_height uses the desktop's current size
    uint16_t output_height;
    uint16_t scale;          // Zero uses the desktop's current DPI percentage
};
static_assert(sizeof(SelectDisplayTargetPayload) == 42);

struct DisplayTargetStatusPayload {
    uint32_t request_id;     // Zero for unsolicited current state
    char active_id[32];      // Empty for the XDR virtual display
    uint16_t source_width;
    uint16_t source_height;
    uint16_t output_width;
    uint16_t output_height;
    uint16_t scale;
    uint8_t status;          // 0 active, 1 invalid, 2 failed/reverted, 3 busy
};
static_assert(sizeof(DisplayTargetStatusPayload) == 47);

struct InputTextResultPayload {
    uint64_t request_seq_id;
    uint8_t status;          // 0 accepted by Windows, 1 rejected
};
static_assert(sizeof(InputTextResultPayload) == 9);

struct WiredBitratePayload {
    uint16_t mbps; // Little-endian. Zero releases the session override.
};
static_assert(sizeof(WiredBitratePayload) == 2);
constexpr bool IsValidWiredBitrate(WiredBitratePayload request) { return request.mbps <= 5000; }

struct WirelessProfilePayload {
    uint16_t width = 1920;
    uint16_t height = 1080;
    uint16_t fps = 60;
    uint16_t bitrate_mbps = 10;
    bool operator==(const WirelessProfilePayload&) const = default;
};
static_assert(sizeof(WirelessProfilePayload) == 8);

struct WirelessPairingInfoPayload {
    char key[64];
    char direct_address[16];
    char relay_address[260];
};
static_assert(sizeof(WirelessPairingInfoPayload) == 340);

constexpr bool IsValidWirelessProfile(const WirelessProfilePayload& profile) {
    const bool fixedSize = (profile.width == 1920 && profile.height == 1080) ||
                           (profile.width == 2560 && profile.height == 1440);
    // Other dimensions are bounded even requests; the host must separately match
    // native-mode requests to this authenticated client's HelloReq dimensions.
    const bool boundedEvenSize = profile.width >= 2 && profile.height >= 2 &&
                                 profile.width <= 8192 && profile.height <= 8192 &&
                                 (profile.width % 2) == 0 && (profile.height % 2) == 0;
    const bool validSize = fixedSize || boundedEvenSize;
    const bool validFps = profile.fps == 30 || profile.fps == 60 || profile.fps == 90 || profile.fps == 120;
    return validSize && validFps && profile.bitrate_mbps >= 3 && profile.bitrate_mbps <= 200;
}

struct HostDisconnectAckPayload {
    uint16_t status;             // 0=VDD session teardown succeeded, 1=VDD removal/restore failed
    uint16_t reserved;
};
static_assert(sizeof(HostDisconnectAckPayload) == 4, "HostDisconnectAckPayload must be 4 bytes");

struct ConfigUpdatePayload {
    uint16_t width;
    uint16_t height;
    uint16_t refresh_hz;
    uint8_t  codec;
    uint8_t  chroma_mode;
    uint8_t  color_space;
    uint8_t  audio_enabled;
    uint8_t  oled_protect_enabled;
    uint8_t  mirror_mode;
    uint32_t target_bitrate_kbps;
};
static_assert(sizeof(ConfigUpdatePayload) == 16, "ConfigUpdatePayload must be 16 bytes");

struct PingPongPayload {
    uint64_t host_send_us;
    uint64_t client_recv_us;
    uint64_t client_send_us;
};
static_assert(sizeof(PingPongPayload) == 24, "PingPongPayload must be 24 bytes");

struct VideoFrameMeta {
    uint32_t frame_id;
    uint16_t width;
    uint16_t height;
    uint8_t  codec;              // VideoCodec
    uint8_t  chroma_mode;        // ChromaMode
    uint8_t  color_space;        // ColorSpace
    uint8_t  flags;              // VideoFrameFlags
    uint32_t capture_us;         // Host DXGI acquire time (us)
    uint32_t convert_us;         // Host D3D11 compute time (us)
    uint32_t encode_us;          // Host NVENC encode time (us)
    uint64_t capture_qpc_us;     // Host monotonic time at capture
    uint64_t send_qpc_us;        // Host monotonic time right before send()
    uint32_t bitrate_kbps;       // Instantaneous measured bitrate
    uint32_t reserved;
};
static_assert(sizeof(VideoFrameMeta) == 48, "VideoFrameMeta must be 48 bytes");

struct AudioPacketMeta {
    uint32_t sample_rate;        // 48000
    uint16_t channels;           // 2
    uint16_t bits_per_sample;    // 16
    uint8_t  codec;              // 0=Raw PCM, 1=Opus
    uint8_t  flags;
    uint16_t frame_samples;      // e.g. 240 (5ms) or 480 (10ms)
    uint32_t sequence;
};
static_assert(sizeof(AudioPacketMeta) == 16, "AudioPacketMeta must be 16 bytes");

struct PenEventPayload {
    float    norm_x;             // [0.0, 1.0] mapped to virtual monitor
    float    norm_y;             // [0.0, 1.0] mapped to virtual monitor
    float    pressure;           // [0.0, 1.0]
    float    tilt_x_deg;         // [-90, +90]
    float    tilt_y_deg;         // [-90, +90]
    float    roll_deg;           // [0, 360) Apple Pencil Pro barrel roll
    float    hover_z;            // [0.0, 1.0]
    uint16_t state;              // PenEventState
    uint16_t buttons;            // PenButtonFlags
    uint32_t action_code;        // PenActionCode
    uint32_t reserved;           // PenModifierFlags plus bits 8..16 pressure strength percent (0/100=default)
};
static_assert(sizeof(PenEventPayload) == 40, "PenEventPayload must be 40 bytes");

inline constexpr uint8_t kMouseButtonMask = 0x1f;
struct MouseEventPayload {
    float x;
    float y;
    uint8_t buttons; // held snapshot: bits 0...4 = left, right, middle, X1, X2
};
static_assert(sizeof(MouseEventPayload) == 9);

struct MouseRelativePayload {
    int16_t dx;
    int16_t dy;
};
static_assert(sizeof(MouseRelativePayload) == 4);

struct MouseModePayload { uint8_t enabled; };
static_assert(sizeof(MouseModePayload) == 1);
struct MouseWheelPayload { int16_t delta; };
static_assert(sizeof(MouseWheelPayload) == 2);

struct TouchPoint {
    uint32_t pointer_id;
    uint16_t state;              // 1=Down, 2=Move, 3=Up, 4=Cancel
    uint16_t reserved;
    float    norm_x;
    float    norm_y;
    float    radius_x;
    float    radius_y;
    float    pressure;
};
static_assert(sizeof(TouchPoint) == 28, "TouchPoint must be 28 bytes");

struct TouchBatchHeader {
    uint8_t  count;              // 0..10
    uint8_t  palm_rejected;      // 1 if pencil active and palm suppressed
    uint16_t reserved;
};
static_assert(sizeof(TouchBatchHeader) == 4, "TouchBatchHeader must be 4 bytes");

struct ClientStatsPayload {
    float    fps;
    uint32_t decode_us;
    uint32_t render_us;
    uint32_t transfer_us;
    uint32_t dropped_frames;
    uint8_t  decoder_is_hw;      // 1=VideoToolbox Hardware, 0=Software fallback
    uint8_t  thermal_state;      // ProcessInfo.ThermalState 0..3
    uint16_t output_flags;       // ClientOutputFlags: evidence from actually presented pixel buffers
    uint16_t output_width;       // Decoded pixel buffer width; 0 means not reported (legacy peer)
    uint16_t output_height;      // Decoded pixel buffer height; 0 means not reported
};
static_assert(sizeof(ClientStatsPayload) == 28, "ClientStatsPayload must be 28 bytes");

// Optional build 7 tail following the 28-byte ClientStatsPayload.
struct ClientCadenceStats {
    float vsync_hz;
    float decoded_fps;       // Complete single frames or matched dual pairs
    float submitted_fps;     // Video drawables committed for presentation
    uint8_t low_power_mode;
};
static_assert(sizeof(ClientCadenceStats) == 13);

// Optional build 8 tail following ClientCadenceStats (41-byte ClientStats).
struct ClientDecodeQueueStats {
    uint32_t mean_wait_us; // Mean decode-enqueue to render-start wait for committed video in the HUD window
};
static_assert(sizeof(ClientDecodeQueueStats) == 4, "ClientDecodeQueueStats must be 4 bytes");

// Optional WebRTC feedback after the 45-byte ClientStats prefix.
struct ClientWebRtcNetworkStats {
    uint32_t rtt_us;              // 0 when unavailable
    uint32_t video_loss_ppm;      // UINT32_MAX when unavailable
    uint32_t received_video_kbps; // 0 when idle or unavailable; excludes non-video traffic
    uint32_t jitter_buffer_us;    // 0 when unavailable
};
static_assert(sizeof(ClientWebRtcNetworkStats) == 16);

enum class WebRtcAdaptationState : uint8_t {
    Unavailable = 0,
    Probing = 1,
    Stable = 2,
    Congestion = 3,
    Recovering = 4,
    Stale = 5,
};

struct SetupStatusPayload { uint32_t stage; uint32_t windows_problem_code; };
static_assert(sizeof(SetupStatusPayload) == 8);

struct LinkDiagnosticsPayload {
    uint8_t  transport_active;          // 1=usbmuxd TCP tunnel, 2=direct wired NIC
    uint8_t  negotiated_rate_state;     // 0=unavailable; 1=exact; 2=lower bound only
    uint8_t  physical_capability_known; // 0=not measured/identified; 1=physical_rate_mbps is valid
    uint8_t  codec;
    uint16_t stream_width;
    uint16_t stream_height;
    uint16_t refresh_hz;                // configured stream cadence, not measured FPS
    uint8_t  color_space;
    uint8_t  chroma_mode;
    uint32_t target_bitrate_kbps;       // encoder target, not link speed
    uint32_t measured_payload_kbps;     // app payload goodput over the sample window
    uint32_t link_rate_mbps;            // valid only when negotiated_rate_known
    uint32_t physical_rate_mbps;        // valid only when physical_capability_known
    float    host_output_fps;           // encoded frames / sample window
    uint8_t  verdict_state;             // optional v1 extension: OutputVerdictState
    uint8_t  reserved_verdict;
    uint16_t verdict_reasons;           // optional v1 extension: OutputVerdictReason mask
    uint32_t rtt_us;                     // optional v2 extension; 0=unavailable
    uint32_t tcp_retransmit_ratio_ppm;   // optional v2 estimate; 0xffffffff=unavailable
    uint8_t  adaptation_state;          // optional v3 extension: WebRtcAdaptationState
    uint8_t  adaptive_send_fps;         // current WebRTC send cap; 0 when unavailable
    uint16_t reserved_adaptation;
};
static_assert(offsetof(LinkDiagnosticsPayload, verdict_state) == 32, "LinkDiagnosticsPayload v1 prefix must stay 32 bytes");
static_assert(offsetof(LinkDiagnosticsPayload, rtt_us) == 36, "LinkDiagnosticsPayload v2 RTT must start at byte 36");
static_assert(offsetof(LinkDiagnosticsPayload, tcp_retransmit_ratio_ppm) == 40, "LinkDiagnosticsPayload v2 retransmit estimate must start at byte 40");
static_assert(offsetof(LinkDiagnosticsPayload, adaptation_state) == 44);
static_assert(sizeof(LinkDiagnosticsPayload) == 48);

struct DisplayStatePayload {
    uint8_t  state;              // DisplayPowerState
    uint8_t  reserved[3];
    uint32_t idle_seconds;
};
static_assert(sizeof(DisplayStatePayload) == 8, "DisplayStatePayload must be 8 bytes");

#pragma pack(pop)

} // namespace tetherxdr

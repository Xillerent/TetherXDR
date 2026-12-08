#pragma once

#include "tetherxdr_protocol.h"
#include <string>
#include <cstdint>

namespace tetherxdr {

enum class VirtualDisplayPlacement : uint32_t { WindowsManaged, Remember, LeftOfPrimary };

struct WebRtcConfig {
    std::string signaling_url;
    std::string stun_url;
    std::string turn_url;
    std::string turn_user;
    std::string turn_password;
    std::string bind_ipv4;
    bool relay_only = false;
    bool operator==(const WebRtcConfig&) const = default;
};

struct AppConfig {
    uint16_t width = 2420;
    uint16_t height = 1668;
    uint16_t refresh_hz = 120;
    VideoCodec codec = VideoCodec::Hevc10Bit;
    uint8_t web_rtc_color_quality = 0; // 0 balanced, 1 detail, 2 max color detail.
    ChromaMode chroma_mode = ChromaMode::DualHw444BaseY; // Default: Dual-Stream HW 4:4:4 10-bit
    ColorSpace color_space = ColorSpace::DisplayP3Sdr;   // Default: 10-bit Display P3 SDR (switchable to HDR10)
    TransportMode transport_mode = TransportMode::Auto;  // Default: Auto (Wired NIC first -> usbmuxd fallback)
    std::string wired_nic_ip = "";                       // Optional manual direct wired IP
    std::string wireless_pairing_key;                    // Empty disables inbound wireless connections
    std::string wireless_relay;                          // Optional relay hostname and port
    WebRtcConfig webrtc;                                 // Empty signaling URL disables WebRTC
    bool wireless_session = false;                      // Only set on the effective streaming configuration
    bool wired_auto_port = true;
    uint16_t wired_preferred_port = kDefaultTcpPort;
    uint16_t tcp_port = kDefaultTcpPort; // Legacy bridge/config alias; normalized to wired_preferred_port.
    uint32_t bitrate_mbps = 180;                         // 40..300 Mbps
    bool audio_enabled = false;                          // Optional low-latency 48kHz PCM audio
    bool mirror_mode = false;                            // false=Extend, true=Duplicate
    VirtualDisplayPlacement display_placement = VirtualDisplayPlacement::LeftOfPrimary;
    bool auto_vdd_manage = true;                         // Auto create VDD on connect & remove on disconnect
    bool oled_protect = true;
    uint32_t oled_idle_seconds = 300;
    bool pen_input_enabled = true;
    bool touch_input_enabled = true;
    std::string language = "zh";                         // "zh" or "en"
    std::string preferred_gpu = "NVIDIA GeForce RTX 4080 Laptop GPU";
};

struct LiveTelemetry {
    bool connected = false;
    uint16_t wired_port = 0;
    bool vdd_installed = false;
    bool vdd_active = false;
    uint32_t vdd_problem = 0;
    bool usbmux_available = false;
    std::string status_text = "Waiting for iPad";
    std::string device_name = "";
    std::string active_transport = "None";
    uint16_t active_width = 2420;
    uint16_t active_height = 1668;
    uint16_t active_hz = 120;
    uint16_t native_width = 2420;
    uint16_t native_height = 1668;
    uint8_t active_codec = static_cast<uint8_t>(VideoCodec::Hevc10Bit);
    uint8_t active_color_space = static_cast<uint8_t>(ColorSpace::DisplayP3Sdr);
    uint8_t active_chroma_mode = static_cast<uint8_t>(ChromaMode::DualHw444BaseY);
    float fps = 0.0f;
    float host_fps = 0.0f;
    float bitrate_mbps = 0.0f;
    uint32_t rtt_us = 0;
    uint32_t tcp_retransmit_ratio_ppm = 0xffffffffu;
    uint8_t negotiated_rate_state = 0;
    uint32_t negotiated_rate_mbps = 0;
    bool physical_capability_known = false;
    uint32_t physical_rate_mbps = 0;
    float capture_ms = 0.0f;
    float convert_ms = 0.0f;
    float encode_ms = 0.0f;
    float transfer_ms = 0.0f;
    float decode_ms = 0.0f;
    float render_ms = 0.0f;
    bool has_client_stats = false;
    bool has_client_cadence = false;
    ClientCadenceStats client_cadence{};
    bool has_client_decode_queue_wait = false;
    uint32_t client_decode_queue_wait_us = 0;
    uint8_t client_thermal_state = 0;
    bool client_hw_decode = false;
    uint16_t client_output_flags = 0;
    uint16_t client_output_width = 0;
    uint16_t client_output_height = 0;
    bool has_client_output_metadata = false;
    uint8_t output_verdict_state = static_cast<uint8_t>(OutputVerdictState::Insufficient);
    uint16_t output_verdict_reasons = 0;
    uint32_t dropped_frames = 0;
};

} // namespace tetherxdr

#pragma once

#include "tetherxdr_protocol.h"
#include <string>
#include <cstdint>

namespace tetherxdr {

struct AppConfig {
    uint16_t width = 2420;
    uint16_t height = 1668;
    uint16_t refresh_hz = 120;
    VideoCodec codec = VideoCodec::Hevc10Bit;
    ChromaMode chroma_mode = ChromaMode::DualHw444BaseY; // Default: Dual-Stream HW 4:4:4 10-bit
    ColorSpace color_space = ColorSpace::DisplayP3Sdr;   // Default: 10-bit Display P3 SDR (switchable to HDR10)
    TransportMode transport_mode = TransportMode::Auto;  // Default: Auto (Wired NIC first -> usbmuxd fallback)
    std::string wired_nic_ip = "";                       // Optional manual direct wired IP
    uint16_t tcp_port = kDefaultTcpPort;
    uint32_t bitrate_mbps = 180;                         // 40..300 Mbps
    bool audio_enabled = false;                          // Optional low-latency 48kHz PCM audio
    bool mirror_mode = false;                            // false=Extend, true=Duplicate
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
    bool vdd_installed = false;
    bool vdd_active = false;
    bool usbmux_available = false;
    std::string status_text = "Waiting for iPad";
    std::string device_name = "";
    std::string active_transport = "None";
    uint16_t active_width = 2420;
    uint16_t active_height = 1668;
    uint16_t active_hz = 120;
    float fps = 0.0f;
    float bitrate_mbps = 0.0f;
    float capture_ms = 0.0f;
    float convert_ms = 0.0f;
    float encode_ms = 0.0f;
    float transfer_ms = 0.0f;
    float decode_ms = 0.0f;
    float render_ms = 0.0f;
    bool has_client_stats = false;
    bool client_hw_decode = false;
    uint32_t dropped_frames = 0;
};

} // namespace tetherxdr

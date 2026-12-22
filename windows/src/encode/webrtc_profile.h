#pragma once

#include "tetherxdr_protocol.h"
#include <algorithm>
#include <cstdint>

namespace tetherxdr {

struct WebRtcVideoProfile {
    uint16_t width, height, fps;
    uint8_t color;
    uint32_t initial_kbps, cap_kbps;
};

// Only the first encoder budget is path dependent. The selected resolution,
// display refresh and user ceiling remain intact for subsequent probing.
inline uint32_t WebRtcStartKbps(const WebRtcVideoProfile& profile, bool direct,
                               bool onLink, uint32_t sessionKbps) {
    if (sessionKbps) return std::min(sessionKbps, profile.cap_kbps);
    const auto startup = direct ? (onLink ? profile.initial_kbps : 4500u) : 2500u;
    return std::min(profile.initial_kbps, startup);
}

// Input is the validated Hello quality extension. A zero field selects the
// automatic setting for that field only. A manual bitrate is a ceiling.
inline WebRtcVideoProfile SelectWebRtcProfile(const WebRtcQualityPayload& quality,
        bool direct, bool boundRelay, bool highRate) {
    constexpr uint32_t kWebRtcDirectKbps = 8000;
    constexpr uint32_t kWebRtcHighRateDirectKbps = 6500;
    constexpr uint32_t kWebRtcDetailDirectKbps = 11000;
    constexpr uint32_t kWebRtcHighRateDetailDirectKbps = 8500;
    constexpr uint32_t kWebRtcMaxColorDirectKbps = 14000;
    constexpr uint32_t kWebRtcHighRateMaxColorDirectKbps = 11000;
    constexpr uint32_t kWebRtcRelayKbps = 1800;
    constexpr uint32_t kWebRtcBoundRelayKbps = 2500;
    constexpr uint32_t kH264Level52MacroblocksPerSecond = 2073600;

    uint16_t width = direct ? 1920 : boundRelay ? 1280 : 960;
    uint16_t height = direct ? 1080 : boundRelay ? 720 : 540;
    uint16_t fpsCap = direct ? 60 : 30;
    if (quality.width != 0) {
        width = quality.width;
        height = quality.height;
    }
    if (quality.fps != 0) fpsCap = quality.fps;
    const auto color = static_cast<uint8_t>(quality.color_quality);
    if (!highRate) {
        if (width > 1920 || height > 1080) {
            width = 1920;
            height = 1080;
        }
        fpsCap = std::min<uint16_t>(fpsCap, 60);
    } else {
        const uint32_t macroblocks = ((width + 15u) / 16u) * ((height + 15u) / 16u);
        for (const uint16_t fps : {uint16_t(90), uint16_t(60), uint16_t(30)}) {
            if (macroblocks * fpsCap <= kH264Level52MacroblocksPerSecond) break;
            fpsCap = std::min(fpsCap, fps);
        }
    }
    uint32_t streamBitrateKbps = direct ? kWebRtcDirectKbps : boundRelay ? kWebRtcBoundRelayKbps : kWebRtcRelayKbps;
    // Explicit iPad settings are transport-independent. Keep the
    // conservative TURN startup only for fully automatic profiles.
    if (direct || quality.width || quality.fps || quality.target_bitrate_mbps) {
        const uint32_t pixelsPerSecond = uint32_t(width) * height * fpsCap;
        const bool maxColor = color == 2;
        const bool detail = color != 0;
        const uint32_t nominalKbps = maxColor ? kWebRtcMaxColorDirectKbps
            : detail ? kWebRtcDetailDirectKbps : kWebRtcDirectKbps;
        const auto scaledKbps = static_cast<uint32_t>(
            uint64_t(nominalKbps) * pixelsPerSecond / (1920u * 1080u * 60u));
        const uint32_t highRefreshKbps = maxColor ? kWebRtcHighRateMaxColorDirectKbps
            : detail ? kWebRtcHighRateDetailDirectKbps : kWebRtcHighRateDirectKbps;
        const auto budgetKbps = fpsCap > 60 ? highRefreshKbps : nominalKbps;
        streamBitrateKbps = std::clamp(scaledKbps, 1000u, budgetKbps);
    }
    // Keep startup bounded independently of the sustainable resolution budget.
    // In particular 2420x1668@120 should not have a lower ceiling than 1080p60.
    const auto base = color == 2 ? kWebRtcMaxColorDirectKbps :
                      color == 1 ? kWebRtcDetailDirectKbps : kWebRtcDirectKbps;
    const auto scaled = uint64_t(base) * width * height * fpsCap / (1920u * 1080u * 60u);
    const auto autoCap = std::max(streamBitrateKbps, static_cast<uint32_t>(std::min<uint64_t>(40000, scaled)));
    const auto cap = quality.target_bitrate_mbps ? quality.target_bitrate_mbps * 1000u : autoCap;
    return {width, height, fpsCap, color, std::min(streamBitrateKbps, cap), cap};
}

} // namespace tetherxdr

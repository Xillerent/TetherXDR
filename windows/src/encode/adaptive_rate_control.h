#pragma once

#include <cstdint>
#include "tetherxdr_protocol.h"

namespace tetherxdr {

struct AdaptiveRateDecision {
    uint32_t bitrate_kbps = 0;
    uint16_t send_fps = 0;
    WebRtcAdaptationState state = WebRtcAdaptationState::Unavailable;
    bool changed = false;
};

// Deterministic WebRTC-only rate controller. Times are monotonic microseconds.
class AdaptiveRateController {
public:
    void Reset(uint32_t initial_kbps, uint32_t cap_kbps, uint16_t cap_fps);
    AdaptiveRateDecision Protect(uint64_t now_us, uint32_t budget_kbps, uint16_t fps);
    AdaptiveRateDecision Update(uint64_t now_us, bool feedback_present, bool feedback_stale,
                                bool congested, bool severe, bool queue_pressure, uint32_t delivered_kbps = 0,
                                bool allow_bitrate_probe = true);
    // A quiet path can rebuild a modest detail budget, never the full motion ceiling.
    AdaptiveRateDecision RestoreDetail(uint64_t now_us);
    uint32_t BitrateKbps() const { return bitrate_kbps_; }
    uint16_t SendFps() const { return send_fps_; }
    WebRtcAdaptationState State() const { return state_; }

private:
    uint64_t congestion_since_us_ = 0;
    uint64_t clean_since_us_ = 0;
    uint64_t probe_since_us_ = 0;
    uint64_t last_rate_reduction_us_ = 0;
    uint64_t last_fps_reduction_us_ = 0;
    uint32_t cap_kbps_ = 0;
    uint32_t bitrate_kbps_ = 0;
    uint16_t cap_fps_ = 0;
    uint16_t send_fps_ = 0;
    uint8_t congestion_samples_ = 0;
    WebRtcAdaptationState state_ = WebRtcAdaptationState::Unavailable;
};

} // namespace tetherxdr

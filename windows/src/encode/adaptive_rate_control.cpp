#include "encode/adaptive_rate_control.h"

#include <algorithm>

namespace tetherxdr {

void AdaptiveRateController::Reset(uint32_t initialKbps, uint32_t capKbps, uint16_t capFps) {
    cap_kbps_ = std::max<uint32_t>(300, capKbps);
    bitrate_kbps_ = std::clamp(initialKbps, std::min<uint32_t>(350, cap_kbps_), cap_kbps_);
    cap_fps_ = std::max<uint16_t>(15, capFps);
    send_fps_ = cap_fps_;
    congestion_since_us_ = clean_since_us_ = probe_since_us_ = 0;
    congestion_samples_ = 0;
    state_ = WebRtcAdaptationState::Probing;
}

AdaptiveRateDecision AdaptiveRateController::Update(uint64_t now, bool feedbackPresent,
        bool feedbackStale, bool congested, bool severe, bool queuePressure, uint32_t deliveredKbps,
        bool allowBitrateProbe) {
    const uint32_t beforeRate = bitrate_kbps_;
    const uint16_t beforeFps = send_fps_;
    if (!feedbackPresent || feedbackStale || congested || !allowBitrateProbe) probe_since_us_ = 0;
    if (!feedbackPresent) {
        state_ = WebRtcAdaptationState::Unavailable;
    } else if (feedbackStale) {
        state_ = WebRtcAdaptationState::Stale;
        congestion_since_us_ = clean_since_us_ = 0;
        congestion_samples_ = 0;
    } else if (congested) {
        clean_since_us_ = 0;
        if (congestion_since_us_ == 0) congestion_since_us_ = now;
        if (congestion_samples_ < 255) ++congestion_samples_;
        if (congestion_samples_ >= 2 || (severe && deliveredKbps > 0)) {
            state_ = WebRtcAdaptationState::Congestion;
            // Rate reduction comes first; keep source cadence unchanged for transient loss.
            const uint32_t floor = std::min<uint32_t>(cap_kbps_, 350);
            const uint32_t step = severe ? 30u : 18u;
            auto nextRate = static_cast<uint32_t>(uint64_t(bitrate_kbps_) * (100u - step) / 100u);
            if (deliveredKbps > 0) {
                const auto deliveredBudget = static_cast<uint32_t>(uint64_t(deliveredKbps) * 95u / 100u);
                nextRate = std::min(nextRate, std::max(bitrate_kbps_ / 4, deliveredBudget));
            }
            bitrate_kbps_ = std::max(floor, nextRate);
            const uint64_t congestedFor = now >= congestion_since_us_ ? now - congestion_since_us_ : 0;
            if ((queuePressure || bitrate_kbps_ == floor) && congestedFor >= 10000000ULL && send_fps_ > 15) {
                send_fps_ = static_cast<uint16_t>(std::max<int>(15, send_fps_ - std::max<int>(1, cap_fps_ / 10)));
            }
        } else {
            state_ = WebRtcAdaptationState::Stable;
        }
    } else {
        congestion_since_us_ = 0;
        congestion_samples_ = 0;
        if (clean_since_us_ == 0) clean_since_us_ = now;
        if (allowBitrateProbe && probe_since_us_ == 0) probe_since_us_ = now;
        if (bitrate_kbps_ < cap_kbps_ || send_fps_ < cap_fps_) {
            state_ = WebRtcAdaptationState::Recovering;
            // A quiet desktop can recover cadence, but says nothing about how
            // much video the path will carry when motion resumes.
            if (probe_since_us_ && now >= probe_since_us_ && now - probe_since_us_ >= 10000000ULL) {
                bitrate_kbps_ = std::min(cap_kbps_, bitrate_kbps_ + std::max<uint32_t>(100, cap_kbps_ / 20));
                probe_since_us_ = now;
            }
            if (now >= clean_since_us_ && now - clean_since_us_ >= 10000000ULL) {
                if (send_fps_ < cap_fps_) send_fps_ = static_cast<uint16_t>(std::min<int>(cap_fps_, send_fps_ + 5));
                clean_since_us_ = now;
            }
        } else {
            state_ = WebRtcAdaptationState::Stable;
        }
    }
    return {bitrate_kbps_, send_fps_, state_, beforeRate != bitrate_kbps_ || beforeFps != send_fps_};
}

} // namespace tetherxdr

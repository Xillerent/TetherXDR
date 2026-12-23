#include "encode/adaptive_rate_control.h"

#include <algorithm>

namespace tetherxdr {

void AdaptiveRateController::Reset(uint32_t initialKbps, uint32_t capKbps, uint16_t capFps) {
    cap_kbps_ = std::max<uint32_t>(300, capKbps);
    bitrate_kbps_ = std::clamp(initialKbps, std::min<uint32_t>(350, cap_kbps_), cap_kbps_);
    cap_fps_ = std::max<uint16_t>(15, capFps);
    send_fps_ = cap_fps_;
    congestion_since_us_ = clean_since_us_ = probe_since_us_ = 0;
    last_rate_reduction_us_ = last_fps_reduction_us_ = 0;
    congestion_samples_ = 0;
    state_ = WebRtcAdaptationState::Probing;
}

AdaptiveRateDecision AdaptiveRateController::RestoreDetail(uint64_t now) {
    const auto old = bitrate_kbps_;
    const auto limit = std::min(cap_kbps_, 6000u);
    if (old < limit && (!last_rate_reduction_us_ || now - last_rate_reduction_us_ >= 2500000ULL)) {
        bitrate_kbps_ = std::min(limit, old + std::clamp(old / 2, 350u, 1500u));
        probe_since_us_ = 0;
        state_ = WebRtcAdaptationState::Probing;
    }
    return {bitrate_kbps_, send_fps_, state_, old != bitrate_kbps_};
}

AdaptiveRateDecision AdaptiveRateController::Protect(uint64_t now, uint32_t budget, uint16_t fps) {
    const auto oldRate = bitrate_kbps_;
    const auto oldFps = send_fps_;
    bitrate_kbps_ = std::min(oldRate, std::max(350u, budget));
    send_fps_ = std::min(oldFps, std::max<uint16_t>(15, fps));
    clean_since_us_ = probe_since_us_ = 0;
    last_rate_reduction_us_ = last_fps_reduction_us_ = now;
    state_ = WebRtcAdaptationState::Congestion;
    return {bitrate_kbps_, send_fps_, state_, oldRate != bitrate_kbps_ || oldFps != send_fps_};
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
            // Bound reductions by elapsed time even if Update is called repeatedly
            // for the same interval. The caller may run faster than network reports.
            const bool rateStepDue = !last_rate_reduction_us_ ||
                (now >= last_rate_reduction_us_ && now - last_rate_reduction_us_ >= 500000ULL);
            if (rateStepDue) {
                last_rate_reduction_us_ = now;
                // Rate reduction comes first; keep source cadence unchanged for transient loss.
                const uint32_t floor = std::min<uint32_t>(cap_kbps_, 350);
                const uint32_t step = severe ? 30u : 18u;
                auto nextRate = static_cast<uint32_t>(uint64_t(bitrate_kbps_) * (100u - step) / 100u);
                if (deliveredKbps > 0) {
                    const auto deliveredBudget = static_cast<uint32_t>(uint64_t(deliveredKbps) * 95u / 100u);
                    nextRate = std::min(nextRate, std::max(bitrate_kbps_ / 4, deliveredBudget));
                }
                bitrate_kbps_ = std::max(floor, nextRate);
            }
            const uint64_t congestedFor = now >= congestion_since_us_ ? now - congestion_since_us_ : 0;
            const bool fpsStepDue = !last_fps_reduction_us_ ||
                (now >= last_fps_reduction_us_ && now - last_fps_reduction_us_ >= 2000000ULL);
            // A high-refresh stream can be down to a few kbit per frame well
            // before hitting the absolute floor. Relieve sustained overload
            // without changing the negotiated display mode or reacting to one spike.
            const bool starved = (severe || deliveredKbps || !queuePressure) &&
                                 send_fps_ > 30 && bitrate_kbps_ < 20u * send_fps_ &&
                                 congestedFor >= 2000000ULL && congestion_samples_ >= 3;
            const bool persistent = (queuePressure || bitrate_kbps_ == std::min<uint32_t>(cap_kbps_, 350)) &&
                                    congestedFor >= 10000000ULL;
            if ((starved || persistent) && send_fps_ > 15 && fpsStepDue) {
                const int next = starved ? std::max<int>(30, send_fps_ * 2 / 3)
                                         : std::max<int>(15, send_fps_ - std::max<int>(1, cap_fps_ / 10));
                send_fps_ = static_cast<uint16_t>(next);
                last_fps_reduction_us_ = now;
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
            state_ = allowBitrateProbe || send_fps_ < cap_fps_
                ? WebRtcAdaptationState::Recovering : WebRtcAdaptationState::Stable;
            // A quiet desktop can recover cadence, but says nothing about how
            // much video the path will carry when motion resumes.
            // Below the normal startup rate, recover with small, confirmed
            // probes. A 40 Mb/s ceiling must not turn 742 kb/s into 2742 in one jump.
            const uint64_t probeInterval = bitrate_kbps_ < 8000 ? 1500000ULL : 2500000ULL;
            if (probe_since_us_ && now >= probe_since_us_ && now - probe_since_us_ >= probeInterval) {
                const auto step = std::max<uint32_t>(100, std::min(cap_kbps_ / 10, bitrate_kbps_ / 4));
                bitrate_kbps_ = std::min(cap_kbps_, bitrate_kbps_ + step);
                probe_since_us_ = now;
            }
            if (now >= clean_since_us_ && now - clean_since_us_ >= 10000000ULL) {
                if (send_fps_ < cap_fps_) send_fps_ = static_cast<uint16_t>(std::min<int>(
                    cap_fps_, send_fps_ + (send_fps_ * 4 <= cap_fps_ * 3 ? 15 : 5)));
                clean_since_us_ = now;
            }
        } else {
            state_ = WebRtcAdaptationState::Stable;
        }
    }
    return {bitrate_kbps_, send_fps_, state_, beforeRate != bitrate_kbps_ || beforeFps != send_fps_};
}

} // namespace tetherxdr

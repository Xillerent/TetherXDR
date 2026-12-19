#pragma once

#include "encode/adaptive_rate_control.h"

#include <algorithm>
#include <cstdint>
#include <cmath>
#include <utility>

namespace tetherxdr {

// Scale only the encoded picture. The iPad desktop, input coordinates and
// display placement keep their selected mode. NV12 needs even dimensions.
inline void FitRelayFrame(uint16_t& width, uint16_t& height, uint32_t kbps) {
    const double bound = kbps >= 1800 ? 1280.0 : 960.0;
    if (!width || !height || (width <= bound && height <= bound * 0.75)) return;
    const double fit = std::min(bound / width, (bound * 0.75) / height);
    width = static_cast<uint16_t>(width * fit) & ~1u;
    height = static_cast<uint16_t>(height * fit) & ~1u;
}

// A lost reference can remain visible after packet delivery recovers. Send
// one clean refresh on recovery, with a timed fallback for continuing loss.
class WebRtcRefresh {
public:
    void Observe(uint64_t now, uint64_t report, uint32_t ppm) {
        if (!report || report == last_report_ || report > now || now - report > 6000000) return;
        last_report_ = report;
        if (ppm == UINT32_MAX) return;
        if (ppm >= 20000 && !loss_since_) loss_since_ = now;
        recovered_ = ppm < 20000;
    }
    bool Due(uint64_t now) const {
        return loss_since_ && (recovered_ || now - loss_since_ >= 1500000) &&
               now - last_idr_ >= 1500000;
    }
    void Sent(uint64_t now) { last_idr_ = now; loss_since_ = 0; }
private:
    uint64_t last_report_ = 0, loss_since_ = 0, last_idr_ = 0;
    bool recovered_ = false;
};

struct WebRtcFeedbackSample {
    uint32_t target_kbps;
    uint32_t host_payload_kbps;
    const ClientWebRtcNetworkStats* network;
    uint64_t network_received_us;
    uint32_t ping_rtt_us;
    uint64_t pong_received_us;
    uint32_t decode_queue_us;
};

// Convert the latest telemetry snapshot to independent observations for rate control.
class WebRtcFeedbackController {
public:
    void Reset(uint32_t initialKbps, uint32_t capKbps, uint16_t capFps) {
        rate_.Reset(initialKbps, capKbps, capFps);
        previous_host_kbps_ = 0;
        min_rtt_ = min_ping_ = UINT32_MAX;
        last_network_us_ = last_pong_us_ = 0;
    }

    AdaptiveRateDecision Update(uint64_t nowUs, const WebRtcFeedbackSample& sample) {
        const auto previousHost = std::exchange(previous_host_kbps_, sample.host_payload_kbps);
        const auto* net = sample.network;
        const bool stale = net && (nowUs < sample.network_received_us ||
                                    nowUs - sample.network_received_us > 6000000ULL);
        const bool validPing = sample.ping_rtt_us && sample.pong_received_us <= nowUs &&
                               nowUs - sample.pong_received_us <= 3000000ULL;
        if (stale || (!net && !validPing))
            return rate_.Update(nowUs, net != nullptr, stale, false, false, false);

        const bool newNetwork = net && sample.network_received_us != last_network_us_;
        const bool newPing = validPing && sample.pong_received_us != last_pong_us_;
        const auto pingRtt = newPing ? sample.ping_rtt_us : 0u;
        if (newPing) last_pong_us_ = sample.pong_received_us;
        if (newNetwork) last_network_us_ = sample.network_received_us;
        // A cached report is neither a second loss event nor a clean recovery sample.
        // A cached report and a new pong must not double count one event.
        if (!newNetwork && (net || !newPing))
            return {rate_.BitrateKbps(), rate_.SendFps(), rate_.State(), false};

        const auto loss = newNetwork && net->video_loss_ppm != UINT32_MAX ? net->video_loss_ppm : 0u;
        // Propagation delay on a distant path is not a growing queue. Keep
        // separate baselines for ICE and application pings (different clocks).
        const auto ice = newNetwork ? net->rtt_us : 0u;
        if (ice) min_rtt_ = std::min(min_rtt_, ice);
        if (pingRtt) min_ping_ = std::min(min_ping_, pingRtt);
        const auto excess = std::max(ice ? ice - min_rtt_ : 0u,
                                     pingRtt ? pingRtt - min_ping_ : 0u);
        const auto rtt = net ? excess : pingRtt;
        const bool highJitter = newNetwork && net->jitter_buffer_us >= 180000;
        const bool networkPressure = loss >= 20000 || rtt >= (net ? 150000u : 280000u) || highJitter;
        const bool queuePressure = (newNetwork || !net) && sample.decode_queue_us >= 120000;

        // The iPad sends the previous half-second sample before polling again. A
        // motion burst can therefore be compared with an idle receiver interval.
        // Require a deficit against both adjacent host windows for throughput alone.
        const auto baseline = networkPressure ? sample.host_payload_kbps
                                              : std::min(previousHost, sample.host_payload_kbps);
        const bool lowThroughput = newNetwork && net->received_video_kbps != 0 &&
            baseline > sample.target_kbps * 55u / 100u &&
            uint64_t(net->received_video_kbps) * 100 < uint64_t(baseline) * 75;
        const auto probeFloor = uint64_t(sample.target_kbps) * 75 / 100;
        const bool trafficConfirmed = sample.host_payload_kbps >= probeFloor &&
            (!net || (newNetwork && net->received_video_kbps >= probeFloor));
        return rate_.Update(nowUs, true, false, networkPressure || lowThroughput || queuePressure,
                            loss >= 80000 || rtt >= 600000, queuePressure || highJitter,
                            lowThroughput && networkPressure ? net->received_video_kbps : 0u,
                            trafficConfirmed);
    }

private:
    AdaptiveRateController rate_;
    uint32_t min_rtt_ = UINT32_MAX, min_ping_ = UINT32_MAX;
    uint32_t previous_host_kbps_ = 0;
    uint64_t last_network_us_ = 0;
    uint64_t last_pong_us_ = 0;
};

} // namespace tetherxdr

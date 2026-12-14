#pragma once

#include "encode/adaptive_rate_control.h"

#include <algorithm>
#include <cstdint>
#include <utility>

namespace tetherxdr {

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
        // Independent high RTT still signals congestion. Older peers can use ping alone.
        if (!newNetwork && !(newPing && (!net || pingRtt >= 280000)))
            return {rate_.BitrateKbps(), rate_.SendFps(), rate_.State(), false};

        const auto loss = newNetwork && net->video_loss_ppm != UINT32_MAX ? net->video_loss_ppm : 0u;
        const auto rtt = std::max(pingRtt, newNetwork ? net->rtt_us : 0u);
        const bool highJitter = newNetwork && net->jitter_buffer_us >= 180000;
        const bool networkPressure = loss >= 20000 || rtt >= 280000 || highJitter;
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
    uint32_t previous_host_kbps_ = 0;
    uint64_t last_network_us_ = 0;
    uint64_t last_pong_us_ = 0;
};

} // namespace tetherxdr

#pragma once

#include "encode/adaptive_rate_control.h"

#include <algorithm>
#include <cstdint>
#include <utility>

namespace tetherxdr {

// Refine the last desktop update with a bounded number of predicted frames.
// They let a low-latency encoder spend residual bits on static text/gradients
// without padding the stream or generating another large keyframe.
class WebRtcStillRefresh {
public:
    void Fresh(uint64_t now) { due_ = now + 90000; remaining_ = 5; }
    // A budget increase often arrives after DXGI has stopped producing frames.
    // Re-encode the retained source, paced and finite, even with no mouse input.
    void Refine(uint64_t now) { due_ = now; remaining_ = 12; }
    bool Due(uint64_t now) {
        if (!remaining_ || now < due_) return false;
        if (now - due_ > 500000) { remaining_ = 0; return false; }
        --remaining_;
        due_ = now + 33000;
        return true;
    }
private:
    uint64_t due_ = 0;
    unsigned remaining_ = 0;
};

// A lost reference can remain visible after packet delivery recovers. Send
// one clean refresh on recovery, with a timed fallback for continuing loss.
class WebRtcRefresh {
public:
    void Observe(uint64_t now, uint64_t report, uint32_t ppm) {
        if (!report || report == last_report_ || report > now || now - report > 6000000) return;
        last_report_ = report;
        if (ppm == UINT32_MAX) return;
        if (ppm >= 20000 && !loss_since_) loss_since_ = now;
        if (ppm >= 80000) need_clean_idr_ = true;
        recovered_ = ppm < 20000;
    }
    bool Due(uint64_t now) const {
        // An IDR sent into a lossy path is not proof of decoder recovery.
        // Reserve one refresh after the first clean report even if the
        // sender already serviced a PLI during the loss burst.
        if (need_clean_idr_ && recovered_) return now - last_idr_ >= 750000;
        return loss_since_ && (recovered_ || now - loss_since_ >= 1500000) &&
               now - last_idr_ >= 1500000;
    }
    void Sent(uint64_t now) {
        last_idr_ = now;
        loss_since_ = 0;
        if (recovered_) need_clean_idr_ = false;
    }
private:
    uint64_t last_report_ = 0, loss_since_ = 0, last_idr_ = 0;
    bool recovered_ = false, need_clean_idr_ = false;
};

struct WebRtcFeedbackSample {
    uint32_t target_kbps;
    uint32_t host_payload_kbps;
    const ClientWebRtcNetworkStats* network;
    uint64_t network_received_us;
    uint32_t ping_rtt_us;
    uint64_t pong_received_us;
    uint32_t decode_queue_us;
    uint32_t output_fps = 0;
    uint32_t encoder_fps = 0;
};

// Issue a finite sequence of higher-quality P frames from the original texture.
// The encoder runs at display Hz even when only a handful of frames change.
// Charge actual bytes against the current link budget, not the temporary
// encoder setting. Never raise the motion budget to the still-image rate.
class WebRtcDetailPass {
public:
    void Observe(uint64_t now, uint64_t report, bool healthy, uint32_t payload,
                 uint32_t target, uint32_t cap, uint32_t fps) {
        if (!healthy || !report || report > now || now - report > 1800000 || target < 1200) {
            Reset();
            return;
        }
        if (report == report_) return;
        report_ = report;
        const auto sparse = std::min(1200u, target / 3);
        if (payload > sparse && !remaining_) { ready_ = true; clean_ = 0; return; }
        if (remaining_) {
            if (payload > target * 9 / 10) Reset();
            return;
        }
        if (!ready_ || ++clean_ < 2) return;
        peak_ = std::min(cap, std::max(4000u, 32000u * std::min(fps, 120u) / 120));
        if (peak_ <= target) return;
        remaining_ = 24;
        bytes_ = 0;
        next_ = now;
        ready_ = false;
    }
    uint32_t Due(uint64_t now, uint32_t target) const {
        if (!remaining_ || now < next_ || now < report_ || now - report_ > 1800000) return 0;
        return std::max(target, remaining_ > 12 ? peak_ / 2 : peak_);
    }
    void Sent(uint64_t now, uint32_t bytes, uint32_t target) {
        if (!remaining_) return;
        --remaining_;
        bytes_ += bytes;
        if (bytes_ >= 640000) remaining_ = 0;
        next_ = now + std::max<uint64_t>(40000, uint64_t(bytes) * 16000 / std::max(target, 1u));
    }
    void Reset() { remaining_ = clean_ = 0; ready_ = true; }
private:
    uint64_t next_ = 0, report_ = 0;
    uint32_t peak_ = 0, remaining_ = 0, bytes_ = 0, clean_ = 0;
    bool ready_ = true;
};

// Convert the latest telemetry snapshot to independent observations for rate control.
class WebRtcFeedbackController {
public:
    void Reset(uint32_t initialKbps, uint32_t capKbps, uint16_t capFps) {
        rate_.Reset(initialKbps, capKbps, capFps);
        quiet_since_ = 0;
        previous_host_kbps_ = 0;
        min_rtt_ = min_ping_ = UINT32_MAX;
        last_network_us_ = last_pong_us_ = 0;
        last_silence_cut_us_ = 0;
    }

    AdaptiveRateDecision Update(uint64_t nowUs, const WebRtcFeedbackSample& sample) {
        const auto previousHost = std::exchange(previous_host_kbps_, sample.host_payload_kbps);
        const auto* net = sample.network;
        if (!net || nowUs < last_network_us_ || nowUs - last_network_us_ > 2500000ULL)
            quiet_since_ = 0;
        const bool stale = net && (nowUs < sample.network_received_us ||
                                    nowUs - sample.network_received_us > 6000000ULL);
        const bool validPing = sample.ping_rtt_us && sample.pong_received_us <= nowUs &&
                               nowUs - sample.pong_received_us <= 3000000ULL;
        // A remote iPad normally sends both stats and pongs. When both stall
        // during motion, continuing at full rate can starve the control channel.
        // Protect the next motion burst even when this window is static.
        if (net && last_network_us_ && nowUs >= last_network_us_ &&
            nowUs - last_network_us_ >= 3000000ULL && !validPing &&
            sample.network_received_us == last_network_us_) {
            if (last_silence_cut_us_ && nowUs - last_silence_cut_us_ < 2000000ULL)
                return {rate_.BitrateKbps(), rate_.SendFps(), rate_.State(), false};
            last_silence_cut_us_ = nowUs;
            return rate_.Protect(nowUs, 1500, 30);
        }
        if (stale || (!net && !validPing))
            return rate_.Update(nowUs, net != nullptr, stale, false, false, false);

        const bool newNetwork = net && sample.network_received_us != last_network_us_;
        const bool newPing = validPing && sample.pong_received_us != last_pong_us_;
        const auto pingRtt = newPing ? sample.ping_rtt_us : 0u;
        if (newPing) last_pong_us_ = sample.pong_received_us;
        if (newNetwork) {
            last_network_us_ = sample.network_received_us;
            last_silence_cut_us_ = 0;
        }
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
        // At a few dozen kb/s a single late packet looks like 16% loss.
        // Ignore sparse loss/jitter and delayed control pongs while idle, but
        // still react to a real ICE queue, decode backlog or feedback blackout.
        const auto loadFloor = std::min(1200u, sample.target_kbps / 3);
        const bool busy = !net || sample.host_payload_kbps >= loadFloor;
        // Control-channel scheduling can delay a pong in isolation. At low
        // load, require corroboration before treating that as a network queue.
        const bool usePing = busy && (!ice || ice - min_rtt_ >= 50000 ||
                                      sample.host_payload_kbps >= sample.target_kbps / 2);
        const auto excess = std::max(ice ? ice - min_rtt_ : 0u,
                                     usePing && pingRtt ? pingRtt - min_ping_ : 0u);
        const auto rtt = net ? excess : pingRtt;
        // Receiver windows lag by one sample. Require two busy host windows
        // for throughput alone, or severe loss for an immediate emergency cut.
        const auto offered = std::min(previousHost, sample.host_payload_kbps);
        const bool collapse = newNetwork && ((busy && loss >= 500000) ||
            (offered >= 1200 && net->received_video_kbps > 0 &&
             uint64_t(net->received_video_kbps) * 8 < offered &&
             (ice >= 250000 || rtt >= 120000 || loss >= 80000)));
        if (collapse || (busy && loss >= 120000)) quiet_since_ = 0;
        if (collapse) return rate_.Protect(nowUs, 1000, 30);
        if (busy && loss >= 120000) {
            const auto ceiling = std::max(1000u, sample.target_kbps / 2);
            const auto delivered = net->received_video_kbps;
            const auto budget = delivered ? std::min(ceiling, std::max(1000u, delivered / 4 * 3)) : ceiling;
            return rate_.Protect(nowUs, budget, 60);
        }
        const bool highJitter = busy && newNetwork && net->jitter_buffer_us >= 180000;
        const bool networkPressure = (busy && loss >= 20000) ||
                                     rtt >= (net ? 150000u : 280000u) || highJitter;
        const bool queuePressure = (newNetwork || !net) && sample.decode_queue_us >= 120000;

        // The iPad sends the previous half-second sample before polling again. A
        // motion burst can therefore be compared with an idle receiver interval.
        // Require a deficit against both adjacent host windows for throughput alone.
        const auto baseline = networkPressure ? sample.host_payload_kbps
                                              : std::min(previousHost, sample.host_payload_kbps);
        const bool lowThroughput = newNetwork && net->received_video_kbps != 0 &&
            baseline > sample.target_kbps * 55u / 100u &&
            uint64_t(net->received_video_kbps) * 100 < uint64_t(baseline) * 75;
        // The two sampling windows are offset. A desktop encoder may
        // undershoot its ceiling even during motion. Require actual delivery
        // relative to the offered load, not simultaneous near-CBR windows.
        // A 24 fps video on a 120 Hz desktop can consume its entire
        // per-frame allocation at just 20% of the nominal encoder rate.
        // Use the captured cadence, with a floor to exclude sparse updates.
        const auto share = sample.encoder_fps && sample.output_fps
            ? std::clamp(50u * sample.output_fps / sample.encoder_fps, 12u, 30u) : 30u;
        const auto probeFloor = std::min(uint64_t(sample.target_kbps) * 30 / 100,
            std::max<uint64_t>(1000, uint64_t(sample.target_kbps) * share / 100));
        const bool trafficConfirmed = loss < 10000 && rtt < 80000 && sample.host_payload_kbps >= probeFloor &&
            (!net || (newNetwork && net->received_video_kbps >= probeFloor / 2 &&
                     uint64_t(net->received_video_kbps) * 4 >=
                         uint64_t(std::min(previousHost, sample.host_payload_kbps)) * 3));
        // Static frames may deliver only tens of kbit/s, or no packets at all.
        // Require independent fresh feedback and working control, never extrapolate
        // a quiet screen to a high-throughput path.
        const bool quiet = newNetwork && validPing && pingRtt < 160000 &&
            sample.ping_rtt_us < 160000 && ice && ice < 160000 && rtt < 60000 &&
            loss < 10000 && net->jitter_buffer_us < 120000 &&
            sample.decode_queue_us < 60000 && !lowThroughput &&
            sample.host_payload_kbps < probeFloor && sample.target_kbps < 6000;
        if (!quiet) quiet_since_ = 0;
        else if (!quiet_since_) quiet_since_ = nowUs;
        auto decision = rate_.Update(nowUs, true, false, networkPressure || lowThroughput || queuePressure,
                            (busy && loss >= 80000) || rtt >= 600000, queuePressure || highJitter,
                            lowThroughput && networkPressure ? net->received_video_kbps : 0u,
                            trafficConfirmed);
        if (quiet && !decision.changed && nowUs - quiet_since_ >= 900000) {
            quiet_since_ = nowUs;
            return rate_.RestoreDetail(nowUs);
        }
        return decision;
    }

private:
    AdaptiveRateController rate_;
    uint32_t min_rtt_ = UINT32_MAX, min_ping_ = UINT32_MAX;
    uint32_t previous_host_kbps_ = 0;
    uint64_t quiet_since_ = 0;
    uint64_t last_network_us_ = 0;
    uint64_t last_pong_us_ = 0;
    uint64_t last_silence_cut_us_ = 0;
};

} // namespace tetherxdr

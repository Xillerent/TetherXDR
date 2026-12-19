#include "encode/webrtc_feedback.h"
#include "transport/webrtc_attempt.h"

using namespace tetherxdr;

int main() {
    constexpr uint64_t second = 1000000;
    WebRtcFeedbackController controller;
    ClientWebRtcNetworkStats net{8000, UINT32_MAX, 100, 1000};
    WebRtcFeedbackSample sample{11000, 100, &net, 0, 0, 0, 0};
    const auto tick = [&](uint64_t seconds) {
        sample.network_received_us = seconds * second;
        return controller.Update(seconds * second, sample);
    };
    controller.Reset(11000, 11000, 120);
    tick(1);
    // Desktop becomes busy. A delayed receive sample then a partly busy
    // interval used to count as two independent deficits (11000 -> 9020).
    sample.host_payload_kbps = 10500;
    tick(2);
    net.received_video_kbps = 6000;
    auto d = tick(3);
    if (d.bitrate_kbps != 11000 || d.send_fps != 120) return 1;
    net.received_video_kbps = 10500;
    if (tick(4).state != WebRtcAdaptationState::Stable) return 2;

    // One noisy report and several normal pongs cannot establish persistent loss.
    net.video_loss_ppm = 30000;
    tick(5);
    for (uint64_t i = 6; i < 12; ++i) {
        sample.ping_rtt_us = 8000;
        sample.pong_received_us = i * second;
        d = controller.Update(i * second, sample);
        if (d.bitrate_kbps != 11000 || d.changed) return 3;
    }
    d = controller.Update(12 * second, sample);
    if (d.state != WebRtcAdaptationState::Stale || d.changed) return 4;

    // Even without a loss counter, sustained under-delivery must lower bitrate.
    net.video_loss_ppm = UINT32_MAX;
    net.received_video_kbps = 5100;
    tick(13);
    d = tick(14);
    if (d.bitrate_kbps != 9020 || d.send_fps != 120) return 5;

    // A severe loss event with low delivery keeps the immediate emergency cut.
    controller.Reset(11000, 11000, 120);
    net.video_loss_ppm = 90000;
    d = tick(15);
    if (d.bitrate_kbps != 4845 || d.send_fps != 120) return 6;
    const auto reduced = d.bitrate_kbps;
    if (controller.Update(16 * second, sample).bitrate_kbps != reduced) return 7;

    // Reconfiguration starts a new history, and actual sustained queue pressure
    // still reduces cadence after the ten-second protection period.
    controller.Reset(11000, 11000, 120);
    net.video_loss_ppm = 0;
    net.jitter_buffer_us = 190000;
    net.received_video_kbps = 10500;
    for (uint64_t i = 17; i < 27; ++i) {
        if (tick(i).send_fps != 120) return 8;
    }
    d = tick(27);
    if (d.send_fps != 108 || d.bitrate_kbps >= 11000) return 9;
    net.jitter_buffer_us = 0;
    tick(28);
    if (tick(38).send_fps != 113) return 10;

    // Missing stats freeze adaptation. Legacy pong-only peers remain supported.
    controller.Reset(11000, 11000, 120);
    sample.network = nullptr;
    sample.ping_rtt_us = 0;
    if (tick(39).state != WebRtcAdaptationState::Unavailable) return 11;
    sample.ping_rtt_us = 300000;
    sample.pong_received_us = 40 * second;
    tick(40);
    if (tick(41).changed) return 12;
    sample.pong_received_us = 42 * second;
    if (tick(42).bitrate_kbps != 9020) return 13;
    if (tick(46).state != WebRtcAdaptationState::Unavailable) return 14;
    // A long idle period must not inflate the first motion burst to the cap.
    controller.Reset(11000, 40000, 120);
    net = {4000, 0, 100, 1000};
    sample = {11000, 100, &net, 0, 0, 0, 0};
    for (uint64_t i = 47; i < 108; ++i)
        if (tick(i).bitrate_kbps != 11000) return 15;
    sample.host_payload_kbps = net.received_video_kbps = 10500;
    for (uint64_t i = 108; i < 118; ++i)
        if (tick(i).bitrate_kbps != 11000) return 16;
    if (tick(118).bitrate_kbps != 13000) return 17;
    // Returning to idle resets the probe timer, even if delivery was healthy.
    sample.target_kbps = 13000;
    net.received_video_kbps = sample.host_payload_kbps = 100;
    if (tick(130).bitrate_kbps != 13000) return 18;
    // Reproduce a distant but stable TURN path with matching Build 76 stats.
    controller.Reset(2500, 2500, 30);
    net = {420000, 0, 2400, 60000};
    sample = {2500, 2400, &net, 0, 480000, 0, 0};
    for (uint64_t i = 131; i < 170; ++i) {
        sample.pong_received_us = i * second;
        if (tick(i).bitrate_kbps != 2500) return 19;
    }
    net.rtt_us += 200000;
    tick(170);
    if (tick(171).bitrate_kbps >= 2500) return 20;
    uint16_t width = 2420, height = 1668;
    FitRelayFrame(width, height, 2500);
    if (width != 1280 || height != 882) return 21;
    width = 960; height = 540;
    FitRelayFrame(width, height, 1800);
    if (width != 960 || height != 540) return 22;

    WebRtcRefresh refresh;
    refresh.Sent(second);
    refresh.Observe(2*second, 2*second, 60000);
    refresh.Observe(3*second, 2*second, 0);
    if (refresh.Due(3*second)) return 23;
    refresh.Observe(3*second, 3*second, 0);
    if (!refresh.Due(3*second)) return 24;
    refresh.Sent(3*second);
    refresh.Observe(4*second, 4*second, 90000);
    if (refresh.Due(5*second) || !refresh.Due(6*second)) return 25;
    refresh.Sent(6*second);
    refresh.Observe(20*second, 7*second, 90000);
    if (refresh.Due(22*second)) return 26;

    WebRtcAttempt attempt;
    using namespace std::chrono_literals;
    auto now = WebRtcAttempt::Clock::time_point{};
    for (int i = 0; i < 40; ++i) {
        std::string id(32, '0');
        id.replace(28, 4, std::to_string(1000+i));
        if (!attempt.IsNew(200, id) || attempt.IsNew(404, id) || attempt.IsNew(200, "invalid")) return 27;
        attempt.Begin(id, now);
        if (attempt.IsNew(200, id) || attempt.CheckDue(now + 100ms)) return 28;
        if (!attempt.CheckDue(now + 1s) || attempt.CheckDue(now + 1100ms)) return 29;
        now += 8s;
    }
    return 0;
}

#include "encode/webrtc_feedback.h"
#include "encode/webrtc_profile.h"
#include "transport/webrtc_attempt.h"
#include "transport/webrtc_control.h"
#include <array>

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
    for (uint64_t i = 108; i < 111; ++i)
        if (tick(i).bitrate_kbps != 11000) return 16;
    if (tick(111).bitrate_kbps != 13750) return 17;
    // Returning to idle resets the probe timer, even if delivery was healthy.
    sample.target_kbps = 13750;
    net.received_video_kbps = sample.host_payload_kbps = 100;
    if (tick(130).bitrate_kbps != 13750) return 18;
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
    // A TURN connection must preserve the iPad's explicit mode and ceiling.
    for (bool bound : {false, true}) {
        for (uint16_t fps : {30, 60, 90, 120}) {
            const auto p = SelectWebRtcProfile({2420,1668,fps,2,40},false,bound,true);
            if (p.width != 2420 || p.height != 1668 || p.fps != fps || p.color != 2 ||
                p.cap_kbps != 40000 || p.initial_kbps < 8000) return 21;
        }
        auto p = SelectWebRtcProfile({1920,1080,120,1,4},false,bound,true);
        if (p.initial_kbps != 4000 || p.cap_kbps != 4000 || p.fps != 120) return 22;
        p = SelectWebRtcProfile({},false,bound,true);
        if (p.fps != 30 || p.width != (bound ? 1280 : 960)) return 30;
        p = SelectWebRtcProfile({0,0,120,0,0},false,bound,true);
        if (p.fps != 120 || p.width != (bound ? 1280 : 960)) return 31;
        p = SelectWebRtcProfile({2420,1668,120,1,0},false,bound,false);
        if (p.fps != 60 || p.width != 1920 || p.height != 1080) return 32;
        p = SelectWebRtcProfile({3840,2160,120,1,40},false,bound,true);
        if (p.fps != 60) return 33;
    }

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
    // The actual 2420x1668@120 / 40 Mb/s ceiling must not cause a full-rate
    // burst on TURN, an Internet direct pair, or a monitor switch.
    const auto maxDetail = SelectWebRtcProfile({2420,1668,120,2,40},true,false,true);
    if (WebRtcStartKbps(maxDetail,true,true,0) != 11000 ||
        WebRtcStartKbps(maxDetail,true,false,0) != 4500 ||
        WebRtcStartKbps(maxDetail,false,false,0) != 2500 ||
        WebRtcStartKbps(maxDetail,true,false,742) != 742 ||
        WebRtcStartKbps(maxDetail,true,false,8000) != 8000) return 34;
    const auto low = SelectWebRtcProfile({1920,1080,60,1,1},true,false,true);
    if (WebRtcStartKbps(low,true,false,0) != 1000 || WebRtcStartKbps(low,true,false,4000) != 1000) return 35;
    controller.Reset(4500,40000,120);
    net = {20000,0,4300,0};
    sample = {4500,4400,&net,0,20000,200*second,0};
    tick(200);
    if (controller.Update(202*second,sample).changed) return 36;
    controller.Update(204*second,sample);
    if (controller.Update(206*second,sample).bitrate_kbps >= 4500) return 37;
    sample.host_payload_kbps = 0;
    if (controller.Update(209*second,sample).changed) return 38;
    using namespace std::chrono_literals;
    WebRtcControlHealth channel;
    const auto start = WebRtcControlHealth::Clock::now();
    channel.Ping(start);
    channel.Ping(start+2s);
    if (channel.Stalled(start+20s)) return 39;
    channel.Ping(start+4s);
    if (channel.Stalled(start+5999ms) || !channel.Stalled(start+6s)) return 40;
    channel.Received();
    if (channel.Stalled(start+20s)) return 41;
    const auto delta = [](int16_t x, int16_t y, PacketType kind = PacketType::InputMouseRelative) {
        std::array<std::byte,sizeof(PacketHeader)+sizeof(MouseRelativePayload)> data{};
        PacketHeader h{kProtocolMagic,kProtocolVersion,static_cast<uint16_t>(kind),0,sizeof(MouseRelativePayload)};
        MouseRelativePayload m{x,y};
        std::memcpy(data.data(),&h,sizeof(h));
        std::memcpy(data.data()+sizeof(h),&m,sizeof(m));
        return data;
    };
    auto a = delta(12,-4), b = delta(8,-6), c = delta(1,2), big = delta(INT16_MAX,0);
    auto keys = delta(8,-6,PacketType::InputKeyboard);
    if (!MergeQueuedMouseDelta(a,b) || b != delta(20,-10) || MergeQueuedMouseDelta(a,c) ||
        MergeQueuedMouseDelta(a,big) || MergeQueuedMouseDelta(a,keys) ||
        MergeQueuedMouseDelta(keys,b) || MergeQueuedMouseDelta({},b)) return 42;
    // Build 79 field trace: sparse frames, 1/6 packet loss, a slow pong
    // and a jitter spike used to drive 3690 down to 850 on an idle desktop.
    controller.Reset(3690,40000,120);
    sample = {3690,26,&net,0,35000,300*second,0};
    net = {35000,166667,31,146};
    tick(300);
    net = {36000,0,47,207463};
    sample.host_payload_kbps = 29;
    if (tick(301).bitrate_kbps != 3690) return 43;
    net = {36000,166667,31,140};
    tick(302);
    sample.ping_rtt_us = 339583;
    sample.pong_received_us = 303*second;
    net = {36000,0,35,4202};
    if (tick(303).bitrate_kbps != 3690) return 44;
    // Smooth content at half the target must still permit sustained growth.
    for (uint64_t i = 304; i < 340; ++i) {
        sample.host_payload_kbps = net.received_video_kbps = sample.target_kbps/2;
        sample.target_kbps = tick(i).bitrate_kbps;
    }
    if (sample.target_kbps < 30000 || sample.target_kbps > 40000) return 45;
    if (SelectWebRtcProfile({2420,1668,120,2,0},true,false,true).cap_kbps != 40000) return 46;
    // The first field run plateaued near 9 Mb/s with 1.6-2.4 Mb/s of
    // successfully delivered 24 fps content on the 120 Hz encoder.
    controller.Reset(9232,40000,120);
    net = {22000,0,1902,3778};
    sample = {9232,1567,&net,0,28000,400*second,0,24,120};
    for (uint64_t i = 400; i <= 403; ++i) {
        sample.pong_received_us = i*second;
        if (i >= 402) sample.ping_rtt_us = 285386;
        d = tick(i);
    }
    if (d.bitrate_kbps <= 9232) return 47;
    WebRtcStillRefresh still;
    if (still.Due(1)) return 48;
    still.Fresh(second);
    if (still.Due(second+89999)) return 49;
    for (int i = 0; i < 5; ++i)
        if (!still.Due(second+90000+i*33000)) return 50;
    if (still.Due(2*second)) return 51;
    still.Fresh(3*second);
    if (still.Due(4*second)) return 52;
    // Build 80, 16:05:26 and 16:16:04. Do not wait for another feedback
    // sample when the next interval might already be a complete blackout.
    controller.Reset(16760,40000,120);
    net = {25000,221344,9394,0};
    sample = {16760,16051,&net,0,83913,500*second,0,120,120};
    d = tick(500);
    if (d.bitrate_kbps > 8380 || d.send_fps != 60 || !d.changed) return 53;
    controller.Reset(4500,40000,120);
    net = {104000,942029,61,0};
    sample = {4500,2667,&net,0,0,0,0,111,120};
    d = tick(501);
    if (d.bitrate_kbps != 1000 || d.send_fps != 30) return 54;
    if (controller.Update(501*second+1,sample).changed) return 55;
    net = {16000,0,950,0};
    for (int i = 502; i <= 513; ++i) {
        sample.target_kbps = d.bitrate_kbps;
        sample.host_payload_kbps = net.received_video_kbps = d.bitrate_kbps;
        d = tick(i);
    }
    if (d.bitrate_kbps <= 1000 || d.send_fps <= 30) return 56;
    // Feedback disappeared with just 4 kb/s of desktop updates at 16:15:48.
    controller.Reset(40000,40000,120);
    net = {64000,0,52,42106};
    sample = {40000,4,&net,0,41610,520*second,0,23,120};
    tick(520);
    d = controller.Update(525*second,sample);
    if (d.bitrate_kbps != 1500 || d.send_fps != 30) return 57;
    controller.Reset(4500,40000,120);
    net = {356000,0,35,0};
    sample = {4500,2504,&net,0,358436,530*second,0,116,120};
    tick(530);
    d = tick(531);
    if (d.bitrate_kbps != 1000 || d.send_fps != 30) return 58;
    // A PLI serviced during heavy loss must not cancel the clean refresh.
    refresh = {};
    refresh.Observe(10*second,10*second,221344);
    refresh.Sent(11*second);
    refresh.Observe(11500000,11500000,0);
    if (refresh.Due(11500000) || !refresh.Due(11750000)) return 59;
    refresh.Sent(11750000);
    if (refresh.Due(14*second)) return 60;

    // A manual ceiling is transport independent, while automatic startup and
    // the automatic ceiling remain unchanged.
    for (bool direct : {false, true}) {
        for (bool bound : {false, true}) {
            const auto manual = SelectWebRtcProfile({3840,2160,60,2,200},direct,bound,true);
            const auto automatic = SelectWebRtcProfile({3840,2160,60,2,0},direct,bound,true);
            const auto low = SelectWebRtcProfile({3840,2160,60,2,1},direct,bound,true);
            if (manual.cap_kbps != 200000 || manual.initial_kbps > 14000 ||
                automatic.cap_kbps != 40000 || low.initial_kbps != 1000 || low.cap_kbps != 1000) return 61;
            if (WebRtcStartKbps(manual,false,false,0) > 2500 ||
                WebRtcStartKbps(manual,true,true,250000) != 200000) return 62;
        }
    }
    // Real, sustained matching traffic can probe beyond the old 40 Mb/s cap.
    controller.Reset(14000,200000,60);
    net = {8000,0,1000,14000};
    sample = {14000,14000,&net,0,8000,600*second,0,60,60};
    d = {};
    for (uint64_t i=600;i<700;++i) {
        sample.target_kbps = sample.host_payload_kbps = net.received_video_kbps =
            i == 600 ? 14000 : d.bitrate_kbps;
        sample.pong_received_us = i*second;
        d = tick(i);
        if (d.bitrate_kbps > 200000) return 63;
    }
    if (d.bitrate_kbps != 200000) return 64;
    // Severe loss at the high ceiling still immediately protects the link.
    net.video_loss_ppm = 500000;
    d = tick(700);
    if (d.bitrate_kbps > 1000 || d.send_fps > 30) return 65;
    // Idle traffic cannot prove a 200 Mb/s link.
    controller.Reset(14000,200000,60);
    net = {8000,0,1000,100};
    sample = {14000,100,&net,0,8000,701*second,0,1,60};
    for (uint64_t i=701;i<730;++i) {
        sample.pong_received_us = i*second;
        if (tick(i).bitrate_kbps != 14000) return 66;
    }
    // TCP wireless uses the same integer Mbps ceiling on the wire.
    if (!IsValidWirelessProfile({1920,1080,60,3}) ||
        !IsValidWirelessProfile({2560,1440,120,200}) ||
        IsValidWirelessProfile({1920,1080,60,2}) ||
        IsValidWirelessProfile({1920,1080,60,201})) return 67;
    return 0;
}

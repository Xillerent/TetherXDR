#include "encode/adaptive_rate_control.h"

#include <iostream>

using namespace tetherxdr;

int main() {
    AdaptiveRateController controller;
    controller.Reset(6000, 6000, 60);
    auto d = controller.Update(2000000, true, false, false, false, false);
    if (d.bitrate_kbps != 6000 || d.send_fps != 60 || d.state != WebRtcAdaptationState::Stable) return 1;
    d = controller.Update(3000000, true, false, true, false, false);
    if (d.bitrate_kbps != 6000 || d.send_fps != 60) return 2; // One noisy sample is ignored.
    d = controller.Update(4000000, true, false, true, false, false);
    if (d.bitrate_kbps >= 6000 || d.send_fps != 60 || d.state != WebRtcAdaptationState::Congestion) return 3;
    const auto reduced = d.bitrate_kbps;
    d = controller.Update(14000000, true, false, true, false, true);
    if (d.send_fps >= 60 || d.bitrate_kbps >= reduced) return 4; // Sustained queue pressure lowers cadence after bitrate.
    const auto fpsAfterCongestion = d.send_fps;
    const auto rateAfterCongestion = d.bitrate_kbps;
    d = controller.Update(15000000, true, true, false, false, false);
    if (d.state != WebRtcAdaptationState::Stale || d.bitrate_kbps >= 6000 || d.send_fps != fpsAfterCongestion) return 5;
    d = controller.Update(25000000, true, false, false, false, false);
    if (d.state != WebRtcAdaptationState::Recovering) return 6;
    for (uint64_t now = 26000000; now <= 35000000; now += 1000000) {
        d = controller.Update(now, true, false, false, false, false);
    }
    if (d.bitrate_kbps <= rateAfterCongestion || d.send_fps <= fpsAfterCongestion) return 7;
    d = controller.Update(36000000, false, false, false, false, false);
    if (d.state != WebRtcAdaptationState::Unavailable) return 8;

    controller.Reset(8000, 40000, 120);
    d = controller.Update(1000000, true, false, false, false, false);
    if (d.bitrate_kbps != 8000 || d.send_fps != 120) return 9;
    d = controller.Update(2000000, true, false, true, true, true, 3000);
    if (d.bitrate_kbps > 3000 || d.send_fps != 120 || d.state != WebRtcAdaptationState::Congestion) return 10;

    // Repeated calls within one feedback interval must not compound reductions.
    const auto firstRate = d.bitrate_kbps;
    for (uint64_t now = 2000001; now < 2500000; now += 1000) {
        d = controller.Update(now, true, false, true, true, true, 3000);
        if (d.bitrate_kbps != firstRate) return 11;
    }
    d = controller.Update(2500000, true, false, true, true, true, 3000);
    if (d.bitrate_kbps >= firstRate) return 12;

    // Sustained queue pressure may lower cadence, at most once per two seconds.
    controller.Reset(6000, 6000, 60);
    controller.Update(1000000, true, false, true, false, true);
    d = controller.Update(1100000, true, false, true, false, true);
    d = controller.Update(11000000, true, false, true, false, true);
    const auto firstFps = d.send_fps;
    if (firstFps >= 60) return 13;
    d = controller.Update(11001000, true, false, true, false, true);
    if (d.send_fps != firstFps) return 14;
    d = controller.Update(13000000, true, false, true, false, true);
    if (d.send_fps >= firstFps) return 15;
    controller.Reset(4500, 40000, 120);
    for (uint64_t i = 1; i <= 3; ++i)
        d = controller.Update(i * 1000000ULL, true, false, true, true, false, 1000);
    if (d.send_fps != 80 || d.bitrate_kbps > 1000) return 16;
    controller.Reset(742, 40000, 120);
    for (uint64_t i = 1; i <= 4; ++i)
        d = controller.Update(i * 1000000ULL, true, false, false, false, false);
    if (d.bitrate_kbps != 927) return 17;
    std::cout << "Adaptive WebRTC controller regression passed.\n";
    return 0;
}

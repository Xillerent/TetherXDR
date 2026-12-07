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
    std::cout << "Adaptive WebRTC controller regression passed.\n";
    return 0;
}

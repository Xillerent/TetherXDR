#include "transport/webrtc_path_fallback.h"

int main() {
    using namespace std::chrono_literals;
    using F = tetherxdr::WebRtcPathFallback;
    const auto t = F::Clock::time_point{};
    F f;
    if (f.ForceRelay(false, false, t) || f.ForceRelay(true, false, t)) return 1;
    f.FailedAttempt(true, false, t);
    if (!f.ForceRelay(true, false, t + 1s) || f.ForceRelay(false, false, t + 1s)) return 2;
    if (!f.ForceRelay(true, false, t + 119s) || f.ForceRelay(true, false, t + 120s)) return 3;
    if (!f.ForceRelay(true, true, t + 120s)) return 4;
    f.FailedAttempt(true, true, t + 120s);
    if (f.ForceRelay(true, false, t + 121s)) return 5;
    f.FailedAttempt(true, false, t + 122s);
    f.FailedAttempt(true, false, t + 125s);
    if (f.ForceRelay(true, false, t + 126s)) return 6;
    f.FailedAttempt(false, false, t + 130s);
    if (f.ForceRelay(true, false, t + 131s)) return 7;
    return 0;
}

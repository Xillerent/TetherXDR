#pragma once

#include <chrono>

namespace tetherxdr {

// Temporary relay preference after a failed automatic ICE/control attempt.
class WebRtcPathFallback {
public:
    using Clock = std::chrono::steady_clock;
    bool ForceRelay(bool relayConfigured, bool explicitRelay, Clock::time_point now) const {
        return relayConfigured && (explicitRelay || now < relay_until_);
    }
    void FailedAttempt(bool relayConfigured, bool explicitRelay, Clock::time_point now) {
        if (!relayConfigured || explicitRelay) return;
        // If relay also fails, allow ordinary ICE again on the very next try.
        relay_until_ = now < relay_until_ ? Clock::time_point{} : now + std::chrono::minutes(2);
    }
private:
    Clock::time_point relay_until_{};
};

} // namespace tetherxdr

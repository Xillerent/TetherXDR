#pragma once

#include <chrono>
#include <cstdint>

namespace tetherxdr {

// Both callbacks use the capture status convention: ready/signal = 1,
// empty/timeout = 0, closed/error = -1. An auto-reset event may still be
// signalled for a frame that a previous poll already consumed.
template <class Clock = std::chrono::steady_clock, class Poll, class Wait>
int WaitForCaptureFrame(uint32_t timeoutMs, Poll poll, Wait wait) {
    using namespace std::chrono;
    const auto deadline = Clock::now() + milliseconds(timeoutMs);
    for (;;) {
        const int status = poll();
        if (status != 0 || timeoutMs == 0) return status;
        const auto remaining = ceil<milliseconds>(deadline - Clock::now()).count();
        if (remaining <= 0) return 0;
        const int wake = wait(static_cast<uint32_t>(remaining));
        if (wake < 0) return -1;
        // An arrival or closure can race the timeout, even before the event
        // callback runs. Poll once more without starting another wait.
        if (wake == 0) return poll();
    }
}

} // namespace tetherxdr

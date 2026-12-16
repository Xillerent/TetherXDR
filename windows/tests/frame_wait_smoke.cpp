#include "capture/frame_wait.h"
#include "core/clock.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>

using namespace std::chrono_literals;
using tetherxdr::WaitForCaptureFrame;

namespace {
struct Clock {
    static inline std::chrono::steady_clock::time_point time{};
    static auto now() { return time; }
};

void Check(bool ok, const char* description) {
    if (!ok) {
        std::fprintf(stderr, "Failed: %s\n", description);
        std::exit(1);
    }
}
} // namespace

int main() {
    // Compare against QPC on both sides of the call. This catches the former
    // multiply-before-divide overflow on machines with long uptime.
    LARGE_INTEGER frequency{}, before{}, after{};
    Check(QueryPerformanceFrequency(&frequency) && frequency.QuadPart > 0, "QPC frequency");
    Check(QueryPerformanceCounter(&before), "QPC before");
    const auto micros = tetherxdr::MonotonicClock::NowMicros();
    Check(QueryPerformanceCounter(&after), "QPC after");
    const auto toMicros = [&](LARGE_INTEGER ticks) {
        return static_cast<uint64_t>(static_cast<long double>(ticks.QuadPart) * 1000000.0L /
                                     frequency.QuadPart);
    };
    Check(micros + 1 >= toMicros(before) && micros <= toMicros(after) + 1, "QPC conversion bracket");
    auto previous = micros;
    for (int i = 0; i < 1000; ++i) {
        const auto current = tetherxdr::MonotonicClock::NowMicros();
        Check(current >= previous, "QPC monotonic");
        previous = current;
    }
    // WGC queued A and signalled its auto-reset event before our first poll.
    bool ready = true;
    bool signalled = true;
    int waits = 0;
    auto poll = [&] {
        if (!ready) return 0;
        ready = false;
        return 1;
    };
    auto wait = [&](uint32_t ms) {
        ++waits;
        Check(ms == 8, "stale signal consumed no time");
        if (signalled) {
            signalled = false;
        } else {
            Clock::time += 500us;
            ready = true; // Frame B arrives just after the second poll.
        }
        return 1;
    };
    Check(WaitForCaptureFrame<Clock>(8, poll, wait) == 1 && waits == 0, "fast path");
    Check(WaitForCaptureFrame<Clock>(8, poll, wait) == 1 && waits == 2, "stale event before B");
    Check(WaitForCaptureFrame<Clock>(0, poll, wait) == 0 && waits == 2, "nonblocking poll");

    const auto start = Clock::now();
    int signals = 0;
    auto noisyWait = [&](uint32_t ms) {
        Check(ms == 8u - signals, "retry must use remaining budget");
        ++signals;
        Clock::time += 1ms;
        return 1;
    };
    Check(WaitForCaptureFrame<Clock>(8, poll, noisyWait) == 0 &&
          Clock::now() - start == 8ms && signals == 8, "signal storm respects deadline");

    int idleWaits = 0;
    auto idle = [&](uint32_t ms) {
        ++idleWaits;
        Clock::time += std::chrono::milliseconds(ms);
        return 0;
    };
    Check(WaitForCaptureFrame<Clock>(8, poll, idle) == 0 && idleWaits == 1, "idle timeout");
    Check(WaitForCaptureFrame<Clock>(8, poll, [&](uint32_t ms) {
        ready = true;
        return idle(ms);
    }) == 1 && idleWaits == 2, "arrival during timeout");

    bool closed = false;
    auto checkClosed = [&] { return closed ? -1 : 0; };
    Check(WaitForCaptureFrame<Clock>(8, checkClosed, [&](uint32_t) {
        closed = true;
        return 1;
    }) == -1, "closed during wait");
    Check(WaitForCaptureFrame<Clock>(8, checkClosed, idle) == -1 && idleWaits == 2, "already closed");
    Check(WaitForCaptureFrame<Clock>(8, poll, [](uint32_t) { return -1; }) == -1, "wait error");
    std::puts("Capture frame wait checks passed.");
}

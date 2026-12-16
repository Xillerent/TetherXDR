#pragma once

#include <windows.h>
#include <cstdint>

namespace tetherxdr {

class MonotonicClock {
public:
    static uint64_t NowMicros() {
        static LARGE_INTEGER freq = []() {
            LARGE_INTEGER f{};
            QueryPerformanceFrequency(&f);
            return f;
        }();
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        if (freq.QuadPart <= 0) return 0;
        const auto ticks = static_cast<uint64_t>(now.QuadPart);
        const auto hz = static_cast<uint64_t>(freq.QuadPart);
        return (ticks / hz) * 1000000ULL +
               static_cast<uint64_t>((static_cast<long double>(ticks % hz) * 1000000.0L) / hz);
    }
};

} // namespace tetherxdr

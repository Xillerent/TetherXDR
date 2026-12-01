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
        return static_cast<uint64_t>((now.QuadPart * 1000000ULL) / static_cast<uint64_t>(freq.QuadPart));
    }
};

} // namespace tetherxdr

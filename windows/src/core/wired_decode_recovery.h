#pragma once
#include <cstdint>

namespace tetherxdr {
// NVENC uses an infinite GOP. If the client has lost its HEVC reference chain,
// a busy host can otherwise keep delivering undecodable P-frames indefinitely.
class WiredDecodeRecovery {
    uint64_t next_allowed_us_ = 0;
public:
    bool NeedsKeyframe(uint64_t now_us, float host_fps, float vsync_hz,
                       float decoded_fps, float presented_fps) {
        // Require an active display link and active video production. An idle
        // desktop or a renderer stall with successful decode doesn't need an IDR.
        if (!(host_fps >= 20 && vsync_hz >= 20 &&
              decoded_fps >= 0 && decoded_fps < 2 &&
              presented_fps >= 0 && presented_fps < 2) ||
            now_us < next_allowed_us_) return false;
        next_allowed_us_ = now_us + 1000000;
        return true;
    }
};
} // namespace tetherxdr

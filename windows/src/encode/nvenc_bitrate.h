#pragma once

#include <algorithm>
#include <cstdint>
#include <limits>

namespace tetherxdr {

// NVENC accepts a uint32_t count of bits per second per session.
struct NvencBitrateAllocation {
    uint32_t total_kbps;
    uint32_t base_bps;
    uint32_t chroma_bps;
};

// WebRTC congestion control can request as little as 100 kbps for SDR.
inline constexpr uint32_t kNvencMinTotalKbps = 100;
inline constexpr uint32_t kNvencMaxTotalKbps = 5000000;

inline constexpr NvencBitrateAllocation AllocateNvencBitrate(uint32_t requested_kbps, bool dual) {
    constexpr uint32_t single_max_kbps = (std::numeric_limits<uint32_t>::max)() / 1000u;
    const uint32_t total = std::clamp(requested_kbps, kNvencMinTotalKbps,
                                      dual ? kNvencMaxTotalKbps : single_max_kbps);
    // Split in whole kbps so the reported total exactly matches the two targets.
    const uint32_t base = dual ? total / 3u : total;
    return {total, base * 1000u, dual ? (total - base) * 1000u : 0u};
}

} // namespace tetherxdr

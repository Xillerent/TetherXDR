#pragma once

#include "tetherxdr_protocol.h"
#include <chrono>
#include <cstring>
#include <span>

namespace tetherxdr {

// Under backlog, adjacent relative movements can be combined without
// crossing button/key transitions or cancelling a reversal at a screen edge.
inline bool MergeQueuedMouseDelta(std::span<const std::byte> previous,
                                  std::span<std::byte> current) {
    const auto read = [](std::span<const std::byte> bytes, MouseRelativePayload& delta) {
        PacketHeader hdr{};
        if (bytes.size() != sizeof(hdr) + sizeof(delta)) return false;
        std::memcpy(&hdr, bytes.data(), sizeof(hdr));
        if (hdr.magic != kProtocolMagic || hdr.version != kProtocolVersion ||
            hdr.type != static_cast<uint16_t>(PacketType::InputMouseRelative) ||
            hdr.payload_size != sizeof(delta)) return false;
        std::memcpy(&delta, bytes.data() + sizeof(hdr), sizeof(delta));
        return true;
    };
    MouseRelativePayload a{}, b{};
    if (!read(previous, a) || !read(current, b)) return false;
    const auto fits = [](int x, int y) {
        return x * y >= 0 && x + y >= INT16_MIN && x + y <= INT16_MAX;
    };
    if (!fits(a.dx, b.dx) || !fits(a.dy, b.dy)) return false;
    b.dx = static_cast<int16_t>(a.dx + b.dx);
    b.dy = static_cast<int16_t>(a.dy + b.dy);
    std::memcpy(current.data() + sizeof(PacketHeader), &b, sizeof(b));
    return true;
}

// The listener may look for a newer connection only after repeated probes
// and complete inbound silence. An idle desktop still receives stats and pongs.
struct WebRtcControlHealth {
    using Clock = std::chrono::steady_clock;
    void Received() { probes = 0; }
    void Ping(Clock::time_point now) {
        if (!probes) first_probe = now;
        if (probes < 3) ++probes;
    }
    bool Stalled(Clock::time_point now) const {
        return probes >= 3 && now - first_probe >= std::chrono::seconds(6);
    }
private:
    Clock::time_point first_probe{};
    unsigned probes = 0;
};

} // namespace tetherxdr

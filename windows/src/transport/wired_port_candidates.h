#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

namespace tetherxdr {

inline constexpr uint16_t kLegacyWiredTcpPort = 27015;
inline constexpr uint16_t kWiredPortRendezvousPort = 27423;

inline bool IsValidWiredPort(int port) {
    return port >= 1 && port <= 65535;
}

inline bool IsValidWiredPortSettings(bool automatic, int port) {
    return IsValidWiredPort(port) && (!automatic || port != kWiredPortRendezvousPort);
}

inline std::vector<uint16_t> WiredPortCandidates(bool automatic, uint16_t preferred) {
    if (!automatic || !IsValidWiredPort(preferred)) return {preferred};
    std::vector<uint16_t> result{preferred};
    for (const uint16_t compatibilityPort : {uint16_t{27420}, kLegacyWiredTcpPort}) {
        if (std::find(result.begin(), result.end(), compatibilityPort) == result.end())
            result.push_back(compatibilityPort);
    }
    return result;
}

} // namespace tetherxdr

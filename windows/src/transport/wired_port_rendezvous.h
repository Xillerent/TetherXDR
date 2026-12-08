#pragma once

#include <winsock2.h>
#include <cstdint>

namespace tetherxdr {

inline constexpr unsigned char kWiredPortQuery[] = {'T', 'X', 'D', 'R', 'P', 'O', 'R', 'T', 1};
inline constexpr unsigned char kWiredPortReplyPrefix[] = {'T', 'X', 'D', 'P', 1, 0};

inline bool QueryWiredServicePort(SOCKET socket, uint16_t& servicePort) {
    servicePort = 0;
    DWORD timeoutMs = 700;
    setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));
    setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));
    int sent = 0;
    while (sent < static_cast<int>(sizeof(kWiredPortQuery))) {
        const int count = send(socket, reinterpret_cast<const char*>(kWiredPortQuery) + sent,
                               static_cast<int>(sizeof(kWiredPortQuery)) - sent, 0);
        if (count <= 0) return false;
        sent += count;
    }
    unsigned char response[8]{};
    int received = 0;
    while (received < static_cast<int>(sizeof(response))) {
        const int count = recv(socket, reinterpret_cast<char*>(response) + received,
                               static_cast<int>(sizeof(response)) - received, 0);
        if (count <= 0) return false;
        received += count;
    }
    for (size_t i = 0; i < sizeof(kWiredPortReplyPrefix); ++i)
        if (response[i] != kWiredPortReplyPrefix[i]) return false;
    const uint16_t port = static_cast<uint16_t>((response[6] << 8) | response[7]);
    if (port == 0) return false;
    servicePort = port;
    return true;
}

} // namespace tetherxdr

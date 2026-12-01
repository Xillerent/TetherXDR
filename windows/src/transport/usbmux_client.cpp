#include "transport/usbmux_client.h"
#include "core/logger.h"

#include <ws2tcpip.h>
#include <regex>
#include <cstring>
#include <mutex>
#include <limits>
#include <unordered_set>
#include <utility>

namespace tetherxdr {

#pragma pack(push, 1)
struct UsbMuxHeader {
    uint32_t length;
    uint32_t version; // 1 = plist protocol
    uint32_t message; // 8 = plist message
    uint32_t tag;
};
#pragma pack(pop)

static bool SendAll(SOCKET s, const char* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        int r = send(s, data + sent, static_cast<int>(len - sent), 0);
        if (r <= 0) return false;
        sent += static_cast<size_t>(r);
    }
    return true;
}

static bool RecvAll(SOCKET s, char* data, size_t len) {
    size_t got = 0;
    while (got < len) {
        int r = recv(s, data + got, static_cast<int>(len - got), 0);
        if (r <= 0) return false;
        got += static_cast<size_t>(r);
    }
    return true;
}

static bool EnsureWinsock() {
    static std::once_flag once;
    static bool ready = false;
    std::call_once(once, [] { WSADATA data{}; ready = WSAStartup(MAKEWORD(2, 2), &data) == 0; });
    return ready;
}

static uint32_t ReadLe32(uint32_t value) {
    const uint8_t* p = reinterpret_cast<const uint8_t*>(&value);
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

static uint32_t WriteLe32(uint32_t value) {
    uint8_t bytes[4]{static_cast<uint8_t>(value), static_cast<uint8_t>(value >> 8),
                     static_cast<uint8_t>(value >> 16), static_cast<uint8_t>(value >> 24)};
    uint32_t encoded = 0;
    std::memcpy(&encoded, bytes, sizeof(encoded));
    return encoded;
}

static std::string XmlUnescape(std::string value) {
    const std::pair<const char*, const char*> entities[] = {
        {"&amp;", "&"}, {"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&apos;", "'"}
    };
    for (const auto& entity : entities) {
        size_t at = 0;
        while ((at = value.find(entity.first, at)) != std::string::npos) {
            value.replace(at, std::strlen(entity.first), entity.second);
            at += std::strlen(entity.second);
        }
    }
    return value;
}

static std::vector<std::string> ExtractDeviceDicts(const std::string& xml) {
    std::vector<std::string> blocks;
    size_t pos = 0;
    while ((pos = xml.find("<dict", pos)) != std::string::npos) {
        size_t openEnd = xml.find('>', pos);
        if (openEnd == std::string::npos) break;
        if (openEnd > pos && xml[openEnd - 1] == '/') { pos = openEnd + 1; continue; }
        size_t cursor = openEnd + 1;
        unsigned depth = 1;
        while (depth && cursor < xml.size()) {
            size_t open = xml.find("<dict", cursor);
            size_t close = xml.find("</dict>", cursor);
            if (close == std::string::npos) break;
            if (open != std::string::npos && open < close) {
                const size_t nestedEnd = xml.find('>', open);
                if (nestedEnd == std::string::npos) break;
                if (nestedEnd == open || xml[nestedEnd - 1] != '/') ++depth;
                cursor = nestedEnd + 1;
            } else {
                --depth;
                if (!depth) {
                    std::string block = xml.substr(pos, close + 7 - pos);
                    if (block.find("<key>DeviceID</key>") != std::string::npos) blocks.push_back(std::move(block));
                    cursor = close + 7;
                    break;
                }
                cursor = close + 7;
            }
        }
        if (depth) break;
        // Advance just past this opening tag rather than past the whole subtree;
        // dictionaries nested in DeviceList still need their own record parsing.
        pos = openEnd + 1;
    }
    return blocks;
}

SOCKET UsbMuxClient::ConnectControlSocket() {
    if (!EnsureWinsock()) return INVALID_SOCKET;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return INVALID_SOCKET;

    DWORD timeoutMs = 1200;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(27015);
    if (inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr) != 1) {
        closesocket(s);
        return INVALID_SOCKET;
    }
    u_long nonBlocking = 1;
    if (ioctlsocket(s, FIONBIO, &nonBlocking) != 0) { closesocket(s); return INVALID_SOCKET; }
    int rc = connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    if (rc != 0) {
        const int err = WSAGetLastError();
        if (err != WSAEWOULDBLOCK && err != WSAEINPROGRESS) { closesocket(s); return INVALID_SOCKET; }
        fd_set writeSet;
        FD_ZERO(&writeSet); FD_SET(s, &writeSet);
        timeval wait{}; wait.tv_sec = 1; wait.tv_usec = 200000;
        if (select(0, nullptr, &writeSet, nullptr, &wait) <= 0) { closesocket(s); return INVALID_SOCKET; }
        int connectError = 0, errorSize = sizeof(connectError);
        if (getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&connectError), &errorSize) != 0 || connectError != 0) {
            closesocket(s); return INVALID_SOCKET;
        }
    }
    nonBlocking = 0;
    if (ioctlsocket(s, FIONBIO, &nonBlocking) != 0) { closesocket(s); return INVALID_SOCKET; }
    return s;
}

bool UsbMuxClient::SendPlistMessage(SOCKET sock, uint32_t tag, const std::string& xmlPlist) {
    if (xmlPlist.size() > std::numeric_limits<uint32_t>::max() - sizeof(UsbMuxHeader)) return false;
    UsbMuxHeader hdr{};
    hdr.length = WriteLe32(static_cast<uint32_t>(sizeof(UsbMuxHeader) + xmlPlist.size()));
    hdr.version = WriteLe32(1);
    hdr.message = WriteLe32(8);
    hdr.tag = WriteLe32(tag);
    if (!SendAll(sock, reinterpret_cast<const char*>(&hdr), sizeof(hdr))) return false;
    return SendAll(sock, xmlPlist.data(), xmlPlist.size());
}

bool UsbMuxClient::RecvPlistMessage(SOCKET sock, std::string& outXml) {
    UsbMuxHeader hdr{};
    if (!RecvAll(sock, reinterpret_cast<char*>(&hdr), sizeof(hdr))) return false;
    const uint32_t length = ReadLe32(hdr.length);
    if (ReadLe32(hdr.version) != 1 || ReadLe32(hdr.message) != 8 ||
        length < sizeof(UsbMuxHeader) || length > 4 * 1024 * 1024) return false;
    size_t payloadLen = length - sizeof(UsbMuxHeader);
    outXml.resize(payloadLen);
    if (payloadLen > 0 && !RecvAll(sock, outXml.data(), payloadLen)) return false;
    return true;
}

bool UsbMuxClient::IsServiceAvailable() {
    SOCKET s = ConnectControlSocket();
    if (s == INVALID_SOCKET) return false;
    closesocket(s);
    return true;
}

std::vector<UsbIosDevice> UsbMuxClient::ListUsbDevices() {
    std::vector<UsbIosDevice> devices;
    SOCKET s = ConnectControlSocket();
    if (s == INVALID_SOCKET) return devices;

    const std::string req =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
        "<plist version=\"1.0\"><dict>\n"
        "<key>MessageType</key><string>ListDevices</string>\n"
        "<key>ClientVersionString</key><string>TetherXDR-0.1</string>\n"
        "<key>ProgName</key><string>TetherXDR</string>\n"
        "</dict></plist>";

    std::string resp;
    bool ok = SendPlistMessage(s, 1, req) && RecvPlistMessage(s, resp);
    closesocket(s);
    if (!ok) return devices;

    // Device records are nested dictionaries inside DeviceList's array. Bound each
    // complete dictionary first so fields from adjacent devices cannot bleed together.
    const std::regex devRe(R"(<key>DeviceID</key>\s*<integer>(\d+)</integer>)");
    const std::regex typeRe(R"(<key>ConnectionType</key>\s*<string>([^<]*)</string>)");
    std::unordered_set<long> seenDeviceIds;
    for (const auto& chunk : ExtractDeviceDicts(resp)) {
        std::smatch mId, mType;
        if (!std::regex_search(chunk, mId, devRe)) continue;
        try {
            const long id = std::stol(mId[1].str());
            if (id <= 0 || id > std::numeric_limits<int32_t>::max()) continue;
            if (!seenDeviceIds.insert(id).second) continue;
            UsbIosDevice d{};
            d.device_id = static_cast<int32_t>(id);
            if (std::regex_search(chunk, mType, typeRe)) d.connection_type = XmlUnescape(mType[1].str());
            if (d.connection_type == "USB" || d.connection_type.empty()) devices.push_back(std::move(d));
        } catch (...) { /* malformed device entry: skip it */ }
    }
    return devices;
}

SOCKET UsbMuxClient::ConnectToDevicePort(int32_t deviceId, uint16_t devicePort) {
    SOCKET s = ConnectControlSocket();
    if (s == INVALID_SOCKET) return INVALID_SOCKET;

    // CRITICAL usbmuxd rule: PortNumber inside plist MUST be network byte order (htons)!
    uint16_t swappedPort = htons(devicePort);
    std::string req =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
        "<plist version=\"1.0\"><dict>\n"
        "<key>MessageType</key><string>Connect</string>\n"
        "<key>DeviceID</key><integer>" + std::to_string(deviceId) + "</integer>\n"
        "<key>PortNumber</key><integer>" + std::to_string(swappedPort) + "</integer>\n"
        "<key>ClientVersionString</key><string>TetherXDR-0.1</string>\n"
        "<key>ProgName</key><string>TetherXDR</string>\n"
        "</dict></plist>";

    std::string resp;
    if (!SendPlistMessage(s, 2, req) || !RecvPlistMessage(s, resp)) {
        closesocket(s);
        return INVALID_SOCKET;
    }

    // Check <key>Number</key><integer>0</integer>
    std::regex numRe(R"(<key>Number</key>\s*<integer>(\d+)</integer>)");
    std::smatch m;
    if (!std::regex_search(resp, m, numRe) || m[1].str() != "0") {
        closesocket(s);
        return INVALID_SOCKET;
    }

    // Keep connect/handshake bounded, and bound later writes too so Stop cannot hang
    // forever behind a stalled peer.
    BOOL nodelay = TRUE;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));
    int bufSize = 4 * 1024 * 1024;
    setsockopt(s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&bufSize), sizeof(bufSize));
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&bufSize), sizeof(bufSize));
    // Lockdown/control replies are bounded above, but the tunneled video stream
    // is intentionally idle between frames. A receive timeout here makes the
    // production RecvLoop mistake a healthy quiet stream for a disconnect.
    // Disconnect() calls shutdown() to interrupt a blocked stream recv; writes
    // remain bounded so a stalled peer cannot indefinitely block shutdown.
    DWORD noReceiveTimeout = 0;
    DWORD streamSendTimeout = 1000;
    if (setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&noReceiveTimeout), sizeof(noReceiveTimeout)) != 0 ||
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&streamSendTimeout), sizeof(streamSendTimeout)) != 0) {
        closesocket(s);
        return INVALID_SOCKET;
    }

    return s;
}

} // namespace tetherxdr

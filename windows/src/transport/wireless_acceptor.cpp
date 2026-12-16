#include "transport/wireless_acceptor.h"
#include "core/logger.h"
#include "tetherxdr_protocol.h"

#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <algorithm>
#include <charconv>
#include <chrono>
#include <string_view>

namespace tetherxdr {
namespace {

bool RelayEndpoint(std::string_view value, std::string& host, std::string& port) {
    if (value.empty() || value.size() > 259) return false;
    const auto separator = value.find(':');
    const auto name = value.substr(0, separator);
    if (name.empty() || name.size() > 253 || name.find_first_not_of(
            "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") != std::string_view::npos) return false;
    port = std::to_string(kRelayTcpPort);
    if (separator != std::string_view::npos) {
        const auto number = value.substr(separator + 1);
        unsigned parsed = 0;
        const auto result = std::from_chars(number.data(), number.data() + number.size(), parsed);
        if (result.ec != std::errc{} || result.ptr != number.data() + number.size() || !parsed || parsed > 65535) return false;
        port = std::to_string(parsed);
    }
    host = name;
    return true;
}

void Close(SOCKET& socket) {
    if (socket == INVALID_SOCKET) return;
    closesocket(socket);
    socket = INVALID_SOCKET;
}

bool IsTailscaleIPv4(const IN_ADDR& address) {
    return (ntohl(address.s_addr) & 0xffc00000u) == 0x64400000u; // 100.64.0.0/10
}

void ConfigureConnectedSocket(SOCKET socket, bool viaRelay = false) {
    u_long nonBlocking = 0;
    ioctlsocket(socket, FIONBIO, &nonBlocking);
    const BOOL enabled = TRUE;
    setsockopt(socket, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&enabled), sizeof(enabled));
    setsockopt(socket, SOL_SOCKET, SO_KEEPALIVE, reinterpret_cast<const char*>(&enabled), sizeof(enabled));
    // Allow enough in-flight data when a Tailscale session takes a relayed path.
    // SO_SNDBUF is an explicit TCP window cap on Windows: 128 KiB limits throughput
    // to roughly 10 Mbps at 100 ms RTT, below common wireless video profiles.
    // Tailscale sockets get a 1 MiB cap (about 80 Mbps at 100 ms RTT).
    const bool tailscale = !viaRelay && IsTailscaleConnection(socket);
    const int sendBuffer = tailscale ? 1024 * 1024 : 128 * 1024;
    setsockopt(socket, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&sendBuffer), sizeof(sendBuffer));
    // Tailscale can temporarily take a relayed path even for an app-level direct connection.
    const DWORD sendTimeout = tailscale ? 4000 : 1200;
    const DWORD recvTimeout = 10000;
    setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&sendTimeout), sizeof(sendTimeout));
    setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&recvTimeout), sizeof(recvTimeout));
}

SOCKET OpenListener() {
    SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET) return listener;
    u_long nonBlocking = 1;
    ioctlsocket(listener, FIONBIO, &nonBlocking);
    const BOOL exclusive = TRUE;
    setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(kWirelessTcpPort);
    if (bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0 || listen(listener, 4) != 0) {
        Close(listener);
        TXDR_LOG_WARN("Could not open the TetherXDR wireless listener on TCP 27421.");
    }
    return listener;
}

SOCKET StartRelay(const std::string& host, const std::string& port, const std::string& room, std::stop_token stop) {
    ADDRINFOEXW hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    ADDRINFOEXW* addresses = nullptr;
    const std::wstring hostName(host.begin(), host.end());
    const std::wstring service(port.begin(), port.end());
    OVERLAPPED lookup{};
    lookup.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!lookup.hEvent) return INVALID_SOCKET;
    HANDLE query = nullptr;
    int status = GetAddrInfoExW(hostName.c_str(), service.c_str(), NS_DNS, nullptr, &hints, &addresses,
                                nullptr, &lookup, nullptr, &query);
    if (status == WSA_IO_PENDING) {
        if (WaitForSingleObject(lookup.hEvent, 1000) != WAIT_OBJECT_0) {
            GetAddrInfoExCancel(&query);
            WaitForSingleObject(lookup.hEvent, INFINITE); // Winsock owns lookup until it signals completion.
        }
        status = GetAddrInfoExOverlappedResult(&lookup);
    }
    CloseHandle(lookup.hEvent);
    if (status != 0 || !addresses) return INVALID_SOCKET;
    SOCKET selected = INVALID_SOCKET;
    const auto deadline = GetTickCount64() + 1200;
    for (auto* addr = addresses; addr && !stop.stop_requested() && GetTickCount64() < deadline; addr = addr->ai_next) {
        SOCKET peer = socket(addr->ai_family, addr->ai_socktype, addr->ai_protocol);
        if (peer == INVALID_SOCKET) continue;
        u_long nonBlocking = 1;
        ioctlsocket(peer, FIONBIO, &nonBlocking);
        bool connected = connect(peer, addr->ai_addr, static_cast<int>(addr->ai_addrlen)) == 0;
        if (!connected && WSAGetLastError() == WSAEWOULDBLOCK) {
            fd_set writable;
            FD_ZERO(&writable);
            FD_SET(peer, &writable);
            timeval timeout{0, 350000};
            int error = 0;
            int length = sizeof(error);
            connected = select(0, nullptr, &writable, nullptr, &timeout) > 0 &&
                getsockopt(peer, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &length) == 0 && error == 0;
        }
        if (connected) {
            const auto registration = "TXR1 HOST " + room + "\n";
            ConfigureConnectedSocket(peer);
            size_t written = 0;
            while (written < registration.size() && !stop.stop_requested()) {
                const int sent = send(peer, registration.data() + written, static_cast<int>(registration.size() - written), 0);
                if (sent <= 0) break;
                written += sent;
            }
            if (written == registration.size()) {
                ioctlsocket(peer, FIONBIO, &nonBlocking);
                selected = peer;
                break;
            }
        }
        Close(peer);
    }
    FreeAddrInfoExW(addresses);
    return selected;
}

} // namespace

bool IsWirelessRelayAddress(const std::string& value) {
    std::string host;
    std::string port;
    return value.empty() || RelayEndpoint(value, host, port);
}

bool IsTailscaleConnection(SOCKET socket) {
    sockaddr_in local{}, peer{};
    int localSize = sizeof(local), peerSize = sizeof(peer);
    return getsockname(socket, reinterpret_cast<sockaddr*>(&local), &localSize) == 0 &&
           getpeername(socket, reinterpret_cast<sockaddr*>(&peer), &peerSize) == 0 &&
           local.sin_family == AF_INET && peer.sin_family == AF_INET &&
           IsTailscaleIPv4(local.sin_addr) && IsTailscaleIPv4(peer.sin_addr);
}

std::vector<std::string> WirelessHostAddresses() {
    ULONG size = 0;
    constexpr ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    if (GetAdaptersAddresses(AF_INET, flags, nullptr, nullptr, &size) != ERROR_BUFFER_OVERFLOW) return {};
    std::vector<uint8_t> storage(size);
    auto* adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(storage.data());
    if (GetAdaptersAddresses(AF_INET, flags, nullptr, adapters, &size) != NO_ERROR) return {};
    std::vector<std::string> addresses;
    for (auto* adapter = adapters; adapter; adapter = adapter->Next) {
        if (adapter->OperStatus != IfOperStatusUp) continue;
        for (auto* entry = adapter->FirstUnicastAddress; entry; entry = entry->Next) {
            auto* address = reinterpret_cast<const sockaddr_in*>(entry->Address.lpSockaddr);
            char buffer[INET_ADDRSTRLEN];
            if (!address || address->sin_family != AF_INET || !inet_ntop(AF_INET, &address->sin_addr, buffer, sizeof(buffer))) continue;
            const bool tailscale = IsTailscaleIPv4(address->sin_addr);
            const bool localNetwork = adapter->IfType == IF_TYPE_ETHERNET_CSMACD || adapter->IfType == IF_TYPE_IEEE80211;
            if (localNetwork || tailscale) addresses.emplace_back(buffer);
        }
    }
    // Keep a physical LAN address first for the existing USB pairing payload;
    // the UI lists any Tailscale address separately for manual selection.
    std::stable_sort(addresses.begin(), addresses.end(), [](const auto& a, const auto& b) {
        const auto isTailscale = [](const std::string& value) {
            IN_ADDR parsed{};
            return inet_pton(AF_INET, value.c_str(), &parsed) == 1 && IsTailscaleIPv4(parsed);
        };
        return !isTailscale(a) && isTailscale(b);
    });
    return addresses;
}

WirelessAcceptor::~WirelessAcceptor() { Stop(); }

void WirelessAcceptor::Stop() {
    if (worker_.joinable()) {
        worker_.request_stop();
        worker_.join();
    }
    std::lock_guard lock(result_mu_);
    Close(ready_);
    ready_crypto_.reset();
    key_.clear();
    relay_.clear();
}

SOCKET WirelessAcceptor::Poll(const std::string& key, const std::string& relay,
                              std::unique_ptr<WirelessCrypto>& crypto, bool& viaRelay) {
    if (key != key_ || relay != relay_) Stop();
    if (!WirelessCrypto::IsPairingKey(key)) return INVALID_SOCKET;
    {
        std::lock_guard lock(result_mu_);
        if (ready_ != INVALID_SOCKET) {
            SOCKET socket = ready_;
            ready_ = INVALID_SOCKET;
            crypto = std::move(ready_crypto_);
            viaRelay = ready_relay_;
            worker_.join();
            if (GetTickCount64() - ready_at_ < 6000) return socket;
            Close(socket);
            crypto.reset();
        }
    }
    if (!worker_.joinable()) {
        key_ = key;
        relay_ = relay;
        worker_ = std::jthread([this](std::stop_token stop) { Listen(stop); });
    }
    return INVALID_SOCKET;
}

void WirelessAcceptor::Listen(std::stop_token stop) {
    SOCKET listener = OpenListener();
    std::string host;
    std::string port;
    const bool useRelay = RelayEndpoint(relay_, host, port);
    const auto room = useRelay ? WirelessCrypto::RelayRoom(key_) : std::string{};
    SOCKET relay = INVALID_SOCKET;
    uint64_t nextRelayAttempt = 0;
    uint64_t relayDeadline = 0;
    std::string relayReply;
    while (!stop.stop_requested()) {
        const auto now = GetTickCount64();
        if (relay != INVALID_SOCKET && now >= relayDeadline) Close(relay);
        if (useRelay && relay == INVALID_SOCKET && now >= nextRelayAttempt) {
            nextRelayAttempt = now + 1200;
            relay = StartRelay(host, port, room, stop);
            relayDeadline = GetTickCount64() + 26000;
            relayReply.clear();
        }
        if (listener == INVALID_SOCKET && relay == INVALID_SOCKET) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }
        fd_set readable;
        FD_ZERO(&readable);
        if (listener != INVALID_SOCKET) FD_SET(listener, &readable);
        if (relay != INVALID_SOCKET) FD_SET(relay, &readable);
        timeval timeout{0, 100000};
        if (select(0, &readable, nullptr, nullptr, &timeout) <= 0) continue;
        SOCKET peer = INVALID_SOCKET;
        bool viaRelay = false;
        if (relay != INVALID_SOCKET && FD_ISSET(relay, &readable)) {
            char buffer[3];
            const auto count = recv(relay, buffer, 3 - static_cast<int>(relayReply.size()), 0);
            if (count > 0) relayReply.append(buffer, count);
            if (count <= 0 || !std::string_view("OK\n").starts_with(relayReply)) Close(relay);
            if (relayReply == "OK\n") {
                peer = relay;
                relay = INVALID_SOCKET;
                viaRelay = true;
            }
        }
        if (peer == INVALID_SOCKET && listener != INVALID_SOCKET && FD_ISSET(listener, &readable))
            peer = accept(listener, nullptr, nullptr);
        if (peer == INVALID_SOCKET) continue;
        ConfigureConnectedSocket(peer, viaRelay);
        auto crypto = std::make_unique<WirelessCrypto>();
        if (!crypto->Accept(peer, key_, stop) || stop.stop_requested()) {
            Close(peer);
            continue;
        }
        Close(listener);
        Close(relay);
        std::lock_guard lock(result_mu_);
        ready_ = peer;
        ready_crypto_ = std::move(crypto);
        ready_at_ = GetTickCount64();
        ready_relay_ = viaRelay;
        return;
    }
    Close(listener);
    Close(relay);
}

} // namespace tetherxdr

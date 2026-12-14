// Link WiredTransport with this loopback substitute for usbmux_client.cpp.
// No Apple service, attached device, pairing key, or fixed local port is used.
#include "transport/wired_transport.h"
#include "transport/usbmux_client.h"

#include <atomic>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>

using namespace tetherxdr;
using namespace std::chrono_literals;

namespace {
using Clock = std::chrono::steady_clock;
sockaddr_in endpoint{};
int32_t deviceId = 42;

void Check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

struct Socket {
    SOCKET value;
    ~Socket() { if (value != INVALID_SOCKET) closesocket(value); }
};

void EchoPong(SOCKET peer, const std::atomic<int>& replies, int expected) {
    DWORD timeout = 2000;
    Check(setsockopt(peer, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout),
                     sizeof(timeout)) == 0, "set peer timeout");
    PacketHeader header{};
    PingPongPayload ping{};
    Check(recv(peer, reinterpret_cast<char*>(&header), sizeof(header), MSG_WAITALL) == sizeof(header)
          && header.type == static_cast<uint16_t>(PacketType::Ping) && header.payload_size == sizeof(ping)
          && recv(peer, reinterpret_cast<char*>(&ping), sizeof(ping), MSG_WAITALL) == sizeof(ping), "read Ping");
    header.type = static_cast<uint16_t>(PacketType::Pong);
    Check(send(peer, reinterpret_cast<const char*>(&header), sizeof(header), 0) == sizeof(header)
          && send(peer, reinterpret_cast<const char*>(&ping), sizeof(ping), 0) == sizeof(ping), "write Pong");
    const auto until = Clock::now() + 2s;
    while (replies.load() < expected && Clock::now() < until) std::this_thread::sleep_for(5ms);
    Check(replies.load() == expected, "Pong not delivered");
}
} // namespace

std::vector<UsbIosDevice> UsbMuxClient::ListUsbDevices() {
    return {{deviceId, "USB"}};
}

SOCKET UsbMuxClient::ConnectToDevicePort(int32_t id, uint16_t port) {
    if (id != deviceId || port != 27420) return INVALID_SOCKET;
    SOCKET client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (client != INVALID_SOCKET &&
        connect(client, reinterpret_cast<sockaddr*>(&endpoint), sizeof(endpoint)) != 0) {
        closesocket(client);
        return INVALID_SOCKET;
    }
    return client;
}

int main() try {
    std::atomic<int> replies{0};
    WiredTransport transport;
    transport.SetPacketCallback([&](const PacketHeader& header, const std::vector<uint8_t>&) {
        if (header.type == static_cast<uint16_t>(PacketType::Pong)) ++replies;
    });
    Socket listener{socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)};
    endpoint.sin_family = AF_INET;
    endpoint.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int length = sizeof(endpoint);
    Check(bind(listener.value, reinterpret_cast<sockaddr*>(&endpoint), length) == 0 &&
          getsockname(listener.value, reinterpret_cast<sockaddr*>(&endpoint), &length) == 0 &&
          listen(listener.value, 1) == 0, "create loopback listener");

    AppConfig config{};
    config.transport_mode = TransportMode::UsbMuxOnly;
    config.wired_auto_port = false;
    config.wired_preferred_port = config.tcp_port = 27420;
    std::string active;
    bool present = false;
    int32_t connectedId = 0;
    Check(transport.Connect(config, active, &present, &connectedId) && present && connectedId == deviceId &&
          transport.ActiveType() == ActiveTransport::Usb, "open simulated USB tunnel");
    Socket peer{accept(listener.value, nullptr, nullptr)};
    Check(peer.value != INVALID_SOCKET && transport.SendPing(), "first Ping");

    // A host pause longer than the entire liveness window must not kill a
    // quiet peer. A late complete packet should also renew that window.
    std::this_thread::sleep_for(8200ms);
    Check(transport.SendPing(), "false disconnect on resume");
    std::this_thread::sleep_for(2s);
    EchoPong(peer.value, replies, 1);

    // The local TCP endpoint stays open and accepts writes, but the iPad has
    // disappeared halfway through a header. The engine keeps probing it.
    Check(send(peer.value, "T", 1, 0) == 1, "send partial header");
    const auto start = Clock::now();
    while (Clock::now() - start < 12s && transport.SendPing()) std::this_thread::sleep_for(500ms);
    Check(!transport.IsConnected() && Clock::now() - start >= 8s, "USB timeout missing or premature");
    transport.Disconnect();

    // A retained USB ID must stay pinned until the engine releases it.
    const auto oldId = deviceId++;
    Check(!transport.Connect(config, active, &present, &connectedId, oldId) && !present && connectedId == 0,
          "stale ID incorrectly matched a new device");
    Check(transport.Connect(config, active, &present, &connectedId) && present && connectedId == deviceId,
          "re-enumerated device unavailable");
    Socket recovered{accept(listener.value, nullptr, nullptr)};
    Check(recovered.value != INVALID_SOCKET && transport.SendPing(), "Ping after reconnect");
    EchoPong(recovered.value, replies, 2);
    transport.Disconnect();
    std::cout << "PASS: quiet resume, delayed Pong, half-open USB, new ID, reconnect\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << "FAIL: " << e.what() << '\n';
    return 1;
}

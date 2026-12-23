// Standalone loopback integration test for WiredTransport. It uses only local TCP
// sockets and simulates the iPad listener; no usbmuxd or external network is used.
#include "transport/wired_transport.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <array>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <iterator>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace tetherxdr;
using namespace std::chrono_literals;

namespace {
constexpr DWORD kIoTimeoutMs = 4000;

struct SocketGuard {
    SOCKET value = INVALID_SOCKET;
    ~SocketGuard() { if (value != INVALID_SOCKET) closesocket(value); }
    SocketGuard() = default;
    explicit SocketGuard(SOCKET s) : value(s) {}
    SocketGuard(const SocketGuard&) = delete;
    SocketGuard& operator=(const SocketGuard&) = delete;
    SOCKET release() { SOCKET s = value; value = INVALID_SOCKET; return s; }
};

void SetTimeouts(SOCKET s) {
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&kIoTimeoutMs), sizeof(kIoTimeoutMs));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&kIoTimeoutMs), sizeof(kIoTimeoutMs));
}

bool SendAll(SOCKET s, const void* data, size_t size) {
    const char* p = static_cast<const char*>(data);
    while (size) {
        const int n = send(s, p, static_cast<int>(size), 0);
        if (n <= 0) return false;
        p += n; size -= static_cast<size_t>(n);
    }
    return true;
}

bool SendFragmented(SOCKET s, const void* data, size_t size) {
    const char* p = static_cast<const char*>(data);
    const size_t pieces[] = {1, 3, 2, 7, 5};
    size_t piece = 0;
    while (size) {
        const size_t count = (std::min)(size, pieces[piece++ % std::size(pieces)]);
        if (!SendAll(s, p, count)) return false;
        p += count; size -= count;
        std::this_thread::sleep_for(1ms);
    }
    return true;
}

bool RecvAll(SOCKET s, void* data, size_t size) {
    char* p = static_cast<char*>(data);
    while (size) {
        const int n = recv(s, p, static_cast<int>(size), 0);
        if (n <= 0) return false;
        p += n; size -= static_cast<size_t>(n);
    }
    return true;
}

bool ReceivePacket(SOCKET s, PacketHeader& header, std::vector<uint8_t>& payload) {
    if (!RecvAll(s, &header, sizeof(header)) || header.payload_size > 1024 * 1024) return false;
    payload.resize(header.payload_size);
    return payload.empty() || RecvAll(s, payload.data(), payload.size());
}

SOCKET MakeListener(uint16_t& port) {
    SocketGuard listener(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
    if (listener.value == INVALID_SOCKET) return INVALID_SOCKET;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (bind(listener.value, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 || listen(listener.value, 1) != 0) return INVALID_SOCKET;
    int len = sizeof(addr);
    if (getsockname(listener.value, reinterpret_cast<sockaddr*>(&addr), &len) != 0) return INVALID_SOCKET;
    port = ntohs(addr.sin_port);
    return listener.release();
}

SOCKET AcceptWithTimeout(SOCKET listener) {
    fd_set readSet;
    FD_ZERO(&readSet); FD_SET(listener, &readSet);
    timeval timeout{5, 0};
    if (select(0, &readSet, nullptr, nullptr, &timeout) <= 0) return INVALID_SOCKET;
    SOCKET client = accept(listener, nullptr, nullptr);
    if (client != INVALID_SOCKET) SetTimeouts(client);
    return client;
}

bool SendHello(SOCKET s) {
    HelloReqPayload hello{};
    hello.native_width = 2420; hello.native_height = 1668; hello.max_refresh_hz = 120;
    hello.scale_x100 = 200; hello.capability_flags = 0x3f;
    std::memcpy(hello.device_name, "Loopback iPad Pro", sizeof("Loopback iPad Pro"));
    PacketHeader hdr{};
    hdr.magic = kProtocolMagic; hdr.version = kProtocolVersion;
    hdr.type = static_cast<uint16_t>(PacketType::HelloReq);
    hdr.payload_size = sizeof(hello); hdr.seq_id = 1;
    return SendFragmented(s, &hdr, sizeof(hdr)) && SendFragmented(s, &hello, sizeof(hello));
}

bool ValidPacket(const PacketHeader& h, PacketType type, size_t payloadSize) {
    return h.magic == kProtocolMagic && h.version == kProtocolVersion &&
           h.type == static_cast<uint16_t>(type) && h.payload_size == payloadSize;
}

struct SharedState {
    std::mutex mutex;
    std::condition_variable cv;
    unsigned hellos = 0;
    unsigned wiredUpdates = 0;
    unsigned disconnects = 0;
    bool callbackSendFailed = false;
    unsigned peerClosures = 0;
    std::string serverError;
};

void SetServerError(SharedState& state, std::string message) {
    std::lock_guard<std::mutex> lock(state.mutex);
    if (state.serverError.empty()) state.serverError = std::move(message);
    state.cv.notify_all();
}

bool WaitFor(SharedState& state, const std::function<bool()>& predicate) {
    std::unique_lock<std::mutex> lock(state.mutex);
    return state.cv.wait_for(lock, 5s, predicate);
}

// malformed: 1 sends bad magic, 2 sends bad protocol version, 0 tests orderly stop.
bool RunSession(WiredTransport& transport, SharedState& state, int malformed, bool sendMedia) {
    uint16_t port = 0;
    SocketGuard listener(MakeListener(port));
    if (listener.value == INVALID_SOCKET) return false;

    std::thread server([&, listenSocket = listener.value] {
        SocketGuard client(AcceptWithTimeout(listenSocket));
        if (client.value == INVALID_SOCKET) { SetServerError(state, "loopback accept timed out"); return; }
        if (!SendHello(client.value)) { SetServerError(state, "fragmented HelloReq send failed"); return; }

        PacketHeader h{}; std::vector<uint8_t> payload;
        if (!ReceivePacket(client.value, h, payload) || !ValidPacket(h, PacketType::HelloAck, sizeof(HelloAckPayload))) {
            SetServerError(state, "invalid HelloAck frame from transport"); return;
        }
        if (sendMedia) {
            if (!(h.flags & kHelloAckHeaderFlagWiredBitrate)) {
                SetServerError(state, "wired bitrate capability missing"); return;
            }
            PacketHeader request{};
            request.magic = kProtocolMagic; request.version = kProtocolVersion;
            request.type = static_cast<uint16_t>(PacketType::WiredBitrate);
            request.payload_size = sizeof(WiredBitratePayload);
            request.seq_id = 2;
            for (uint16_t mbps : {5000, 0}) {
                if (!SendFragmented(client.value, &request, sizeof(request)) ||
                    !SendFragmented(client.value, &mbps, sizeof(mbps))) {
                    SetServerError(state, "wired bitrate change failed"); return;
                }
                ++request.seq_id;
            }
            if (!ReceivePacket(client.value, h, payload) || !ValidPacket(h, PacketType::AudioPacket, sizeof(AudioPacketMeta) + 8)) {
                SetServerError(state, "audio frame header or length was corrupted"); return;
            }
            AudioPacketMeta audio{};
            std::memcpy(&audio, payload.data(), sizeof(audio));
            const std::array<uint8_t, 8> expectedPcm{0, 1, 2, 3, 4, 5, 6, 7};
            if (audio.sample_rate != 48000 || std::memcmp(payload.data() + sizeof(audio), expectedPcm.data(), expectedPcm.size()) != 0) {
                SetServerError(state, "audio metadata or payload mismatch"); return;
            }
            if (!ReceivePacket(client.value, h, payload) || !ValidPacket(h, PacketType::VideoFrame, sizeof(VideoFrameMeta) + 5)) {
                SetServerError(state, "video frame header or length was corrupted"); return;
            }
            VideoFrameMeta video{};
            std::memcpy(&video, payload.data(), sizeof(video));
            const std::array<uint8_t, 5> expectedVideo{0x26, 0x01, 0xaa, 0xbb, 0xcc};
            if (video.frame_id != 77 || video.width != 2420 ||
                std::memcmp(payload.data() + sizeof(video), expectedVideo.data(), expectedVideo.size()) != 0) {
                SetServerError(state, "video metadata or payload mismatch"); return;
            }
        }

        if (malformed) {
            PacketHeader bad{};
            bad.magic = malformed == 1 ? 0u : kProtocolMagic;
            bad.version = malformed == 2 ? static_cast<uint16_t>(kProtocolVersion + 1) : kProtocolVersion;
            bad.type = static_cast<uint16_t>(PacketType::Ping);
            if (!SendFragmented(client.value, &bad, sizeof(bad))) { SetServerError(state, "invalid header send failed"); return; }
        }

        // Once the client calls Disconnect, shutdown must unblock this receive.
        char byte = 0;
        const int n = recv(client.value, &byte, 1, 0);
        if (n != 0) {
            SetServerError(state, n > 0 ? "unexpected extra bytes after expected frames" : "peer did not close cleanly before timeout/error");
        } else {
            std::lock_guard<std::mutex> lock(state.mutex);
            ++state.peerClosures;
            state.cv.notify_all();
        }
    });

    unsigned expectedHellos, expectedDisconnects, expectedPeerClosures;
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        expectedHellos = state.hellos + 1;
        expectedDisconnects = state.disconnects + 1;
        expectedPeerClosures = state.peerClosures + 1;
    }
    AppConfig config{};
    config.transport_mode = TransportMode::WiredNic;
    config.wired_nic_ip = "127.0.0.1";
    config.tcp_port = port;
    std::string active;
    if (!transport.Connect(config, active) || active != "Wired NIC") {
        transport.Disconnect();
        if (server.joinable()) server.join();
        return false;
    }
    bool helloOk = WaitFor(state, [&] { return state.hellos >= expectedHellos || !state.serverError.empty(); });

    bool mediaOk = true;
    if (helloOk && sendMedia) {
        helloOk = WaitFor(state, [&] { return state.wiredUpdates == 2 || !state.serverError.empty(); });
        AudioPacketMeta audio{}; audio.sample_rate = 48000; audio.channels = 2; audio.bits_per_sample = 16;
        const std::array<uint8_t, 8> pcm{0, 1, 2, 3, 4, 5, 6, 7};
        VideoFrameMeta video{}; video.frame_id = 77; video.width = 2420; video.height = 1668;
        const std::array<uint8_t, 5> bitstream{0x26, 0x01, 0xaa, 0xbb, 0xcc};
        mediaOk = transport.SendAudioPacket(audio, pcm.data(), static_cast<uint32_t>(pcm.size())) &&
                  transport.SendVideoFrame(video, bitstream.data(), static_cast<uint32_t>(bitstream.size()));
    }
    bool disconnectObserved = true;
    if (malformed) {
        disconnectObserved = WaitFor(state, [&] { return state.disconnects >= expectedDisconnects || !state.serverError.empty(); });
        disconnectObserved = disconnectObserved && !transport.IsConnected();
        // Remote protocol failure must retire the host socket without waiting
        // for the caller's later Disconnect() cleanup.
        disconnectObserved = disconnectObserved && WaitFor(state, [&] { return state.peerClosures >= expectedPeerClosures || !state.serverError.empty(); });
    }
    transport.Disconnect();
    if (server.joinable()) server.join();

    std::lock_guard<std::mutex> lock(state.mutex);
    return helloOk && mediaOk && disconnectObserved && !state.callbackSendFailed && state.serverError.empty();
}
bool DisconnectInterruptsBlockedSend() {
    uint16_t port = 0;
    SocketGuard listener(MakeListener(port));
    if (listener.value == INVALID_SOCKET) return false;
    std::atomic<bool> release{false};
    std::thread server([&] {
        SocketGuard client(AcceptWithTimeout(listener.value));
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (!release.load() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(5ms);
        // Intentionally do not read, so a large send encounters backpressure.
    });
    WiredTransport transport;
    std::atomic<unsigned> disconnects{0};
    transport.SetDisconnectCallback([&] { ++disconnects; });
    AppConfig config{};
    config.transport_mode = TransportMode::WiredNic;
    config.wired_nic_ip = "127.0.0.1";
    config.tcp_port = port;
    std::string active;
    if (!transport.Connect(config, active)) {
        release.store(true);
        server.join();
        return false;
    }
    std::vector<uint8_t> payload(16u * 1024u * 1024u, 0x5a);
    std::atomic<bool> started{false};
    std::thread sender([&] {
        started.store(true);
        transport.SendPacket(PacketType::Ping, payload.data(), static_cast<uint32_t>(payload.size()));
    });
    while (!started.load()) std::this_thread::yield();
    std::this_thread::sleep_for(100ms);
    const auto start = std::chrono::steady_clock::now();
    transport.Disconnect();
    const auto elapsed = std::chrono::steady_clock::now() - start;
    release.store(true);
    sender.join();
    server.join();
    // A slow machine may add scheduling delay; the peer holds the connection
    // for five seconds, so waiting for peer close must still fail this check.
    return elapsed < 3s && !transport.IsConnected() && disconnects.load() == 0;
}

}

int main() {
    WSADATA winsock{};
    if (WSAStartup(MAKEWORD(2, 2), &winsock) != 0) { std::cerr << "WSAStartup failed\n"; return 1; }
    int result = 0;
    {
        WiredTransport transport;
        SharedState state;
        transport.SetPacketCallback([&](const PacketHeader& header, const std::vector<uint8_t>& payload) {
            if (header.type == static_cast<uint16_t>(PacketType::WiredBitrate)) {
                std::lock_guard<std::mutex> lock(state.mutex);
                const WiredBitratePayload expected{static_cast<uint16_t>(state.wiredUpdates ? 0 : 5000)};
                if (payload.size() != sizeof(expected) || std::memcmp(payload.data(), &expected, sizeof(expected)))
                    state.serverError = "wrong wired bitrate value";
                ++state.wiredUpdates;
                state.cv.notify_all();
                return;
            }
            if (header.type != static_cast<uint16_t>(PacketType::HelloReq) || payload.size() != sizeof(HelloReqPayload)) return;
            HelloAckPayload ack{};
            ack.stream_width = 2420; ack.stream_height = 1668; ack.refresh_hz = 120;
            ack.codec = static_cast<uint8_t>(VideoCodec::Hevc10Bit);
            ack.chroma_mode = static_cast<uint8_t>(ChromaMode::Yuv420);
            ack.transport_active = 2;
            ack.target_bitrate_kbps = 90000;
            const bool sent = transport.SendPacket(PacketType::HelloAck, &ack, sizeof(ack), kHelloAckHeaderFlagWiredBitrate);
            std::lock_guard<std::mutex> lock(state.mutex);
            ++state.hellos;
            state.callbackSendFailed |= !sent;
            state.cv.notify_all();
        });
        transport.SetDisconnectCallback([&] {
            std::lock_guard<std::mutex> lock(state.mutex);
            ++state.disconnects;
            state.cv.notify_all();
        });

        const bool first = RunSession(transport, state, 1, true);
        const bool second = RunSession(transport, state, 2, false);
        const bool third = RunSession(transport, state, 0, false);
        const bool blockedSend = DisconnectInterruptsBlockedSend();
        if (!first || !second || !third || !blockedSend) {
            std::lock_guard<std::mutex> lock(state.mutex);
            std::cerr << "transport loopback test failed";
            if (!state.serverError.empty()) std::cerr << ": " << state.serverError;
            std::cerr << "\n";
            result = 1;
        }
    }
    WSACleanup();
    if (!result) std::cout << "transport loopback test passed\n";
    return result;
}

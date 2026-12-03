#pragma once

#include <winsock2.h>
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "core/config.h"
#include "tetherxdr_protocol.h"

namespace tetherxdr {

class WiredTransport {
public:
    WiredTransport();
    ~WiredTransport();

    bool Connect(const AppConfig& cfg, std::string& outActiveTransport, bool* usbDevicePresent = nullptr,
                 int32_t* connectedUsbId = nullptr, int32_t retainedUsbId = 0);
    void Disconnect();
    uint32_t ActiveNicIndex() const { return active_nic_index_.load(); }
    bool IsConnected() const { return connected_.load(); }

    bool SendPacket(PacketType type, const void* payload, uint32_t payloadSize, uint32_t flags = 0);
    bool SendVideoFrame(const VideoFrameMeta& meta, const uint8_t* bitstream, uint32_t bitstreamSize);
    bool SendAudioPacket(const AudioPacketMeta& meta, const uint8_t* pcm, uint32_t pcmSize);
    bool SendPing();

    using PacketCallback = std::function<void(const PacketHeader&, const std::vector<uint8_t>&)>;
    void SetPacketCallback(PacketCallback cb) { on_packet_ = std::move(cb); }

    using DisconnectCallback = std::function<void()>;
    void SetDisconnectCallback(DisconnectCallback cb) { on_disconnect_ = std::move(cb); }

private:
    SOCKET TryConnectWiredNic(const std::string& manualIp, uint16_t port);
    SOCKET TryConnectTcpWithTimeout(const std::string& ip, uint16_t port, int timeoutMs);
    void RecvLoop(SOCKET socket);
    bool SendBuffersLocked(WSABUF* buffers, DWORD count, DWORD expected);
    void BreakSocketLocked();

    SOCKET sock_ = INVALID_SOCKET;
    std::atomic<bool> connected_{false};
    std::atomic<uint32_t> active_nic_index_{0};
    bool winsock_ok_ = false;
    std::atomic<uint64_t> send_seq_{1};
    // lifecycle_mu_ owns recv_thread_; send_mu_ protects sock_ and serializes whole frames.
    std::mutex lifecycle_mu_;
    std::mutex send_mu_;
    std::thread recv_thread_;
    PacketCallback on_packet_;
    DisconnectCallback on_disconnect_;
};

} // namespace tetherxdr

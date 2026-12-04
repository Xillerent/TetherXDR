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
#include "transport/wireless_acceptor.h"

namespace tetherxdr {

class WiredTransport {
public:
    WiredTransport();
    ~WiredTransport();

    bool Connect(const AppConfig& cfg, std::string& outActiveTransport, bool* usbDevicePresent = nullptr,
                 int32_t* connectedUsbId = nullptr, int32_t preferredUsbId = 0);
    void Disconnect();
    void StopWireless() { wireless_acceptor_.Stop(); }
    uint32_t ActiveNicIndex() const { return active_nic_index_.load(); }
    bool IsConnected() const { return connected_.load(); }
    ActiveTransport ActiveType() const { return active_type_.load(); }
    bool IsWireless() const {
        const auto type = ActiveType();
        return type == ActiveTransport::WirelessDirect || type == ActiveTransport::WirelessRelay;
    }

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
    WirelessAcceptor wireless_acceptor_;
    std::unique_ptr<WirelessCrypto> wireless_crypto_;
    std::vector<uint8_t> wireless_send_buffer_;
    std::atomic<ActiveTransport> active_type_{ActiveTransport::None};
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

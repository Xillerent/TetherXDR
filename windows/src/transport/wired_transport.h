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
#ifdef TETHERXDR_ENABLE_WEBRTC
#include "transport/webrtc_host.h"
#endif

namespace tetherxdr {

struct WirelessTcpStats {
    uint64_t connection_time_ms = 0;
    uint64_t bytes_out = 0;
    uint32_t bytes_retrans = 0;
};

class WiredTransport {
public:
    WiredTransport();
    ~WiredTransport();

    bool Connect(const AppConfig& cfg, std::string& outActiveTransport, bool* usbDevicePresent = nullptr,
                 int32_t* connectedUsbId = nullptr, int32_t preferredUsbId = 0);
    void Disconnect();
    void StopWireless();
    uint32_t ActiveNicIndex() const { return active_nic_index_.load(); }
    uint16_t ActivePort() const { return active_port_.load(); }
    bool IsConnected() const { return connected_.load(); }
    ActiveTransport ActiveType() const { return active_type_.load(); }
    bool IsWebRtc() const {
        const auto type = ActiveType();
        return type == ActiveTransport::WebRtcDirect || type == ActiveTransport::WebRtcRelay ||
               type == ActiveTransport::WebRtcUnknown;
    }
    bool IsWireless() const {
        const auto type = ActiveType();
        return type == ActiveTransport::WirelessDirect || type == ActiveTransport::WirelessRelay || IsWebRtc();
    }
    bool ConsumeWebRtcKeyframeRequest();
    bool SupportsHighRateWebRtcVideo();
    bool WebRtcOnLink() const { return webrtc_on_link_.load(); }
    void SetWebRtcImmediatePlayout(bool enabled);

    bool SendPacket(PacketType type, const void* payload, uint32_t payloadSize, uint32_t flags = 0);
    bool SendVideoFrame(const VideoFrameMeta& meta, const uint8_t* bitstream, uint32_t bitstreamSize);
    bool SendAudioPacket(const AudioPacketMeta& meta, const uint8_t* pcm, uint32_t pcmSize);
    bool SendPing(uint64_t hostSendUs = 0);
    void SetWirelessTcpBitrate(uint32_t mbps);
    bool QueryWirelessTcpStats(WirelessTcpStats& out);

    using PacketCallback = std::function<void(const PacketHeader&, const std::vector<uint8_t>&)>;
    void SetPacketCallback(PacketCallback cb) { on_packet_ = std::move(cb); }

    using DisconnectCallback = std::function<void()>;
    void SetDisconnectCallback(DisconnectCallback cb) { on_disconnect_ = std::move(cb); }

private:
    SOCKET TryConnectWiredNic(const std::string& manualIp, const std::vector<uint16_t>& ports);
    SOCKET TryConnectTcpWithTimeout(const std::string& ip, uint16_t port, int timeoutMs);
    void RecvLoop(SOCKET socket);
    bool SendBuffersLocked(WSABUF* buffers, DWORD count, DWORD expected);
    void BreakSocketLocked();

    SOCKET sock_ = INVALID_SOCKET;
    WirelessAcceptor wireless_acceptor_;
#ifdef TETHERXDR_ENABLE_WEBRTC
    WebRtcHost webrtc_host_;
    std::shared_ptr<WebRtcSession> webrtc_session_;
    void ReceiveWebRtc(const std::shared_ptr<WebRtcSession>& session);
#endif
    std::unique_ptr<WirelessCrypto> wireless_crypto_;
    std::vector<uint8_t> wireless_send_buffer_;
    std::atomic<ActiveTransport> active_type_{ActiveTransport::None};
    std::atomic<bool> webrtc_on_link_{false};
    std::atomic<bool> connected_{false};
    std::atomic<uint32_t> active_nic_index_{0};
    std::atomic<uint16_t> active_port_{0};
    bool winsock_ok_ = false;
    std::atomic<uint64_t> send_seq_{1};
    // Only the sender advances the ping window. RecvLoop clears it on a full packet.
    std::atomic<uint64_t> usb_waiting_since_us_{0};
    uint64_t last_usb_ping_us_ = 0; // send_mu_
    // lifecycle_mu_ owns recv_thread_; send_mu_ protects sock_ and serializes whole frames.
    std::mutex lifecycle_mu_;
    std::mutex send_mu_;
    // Socket shutdown may interrupt a blocked send; close and assignment also hold send_mu_.
    std::mutex socket_mu_;
    std::thread recv_thread_;
    PacketCallback on_packet_;
    DisconnectCallback on_disconnect_;
};

} // namespace tetherxdr

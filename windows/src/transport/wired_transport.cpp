#include "transport/wired_transport.h"
#include "transport/usbmux_client.h"
#include "transport/wired_port_candidates.h"
#include "transport/wired_port_rendezvous.h"
#include "core/clock.h"
#include "core/usb_link_diagnostic.h"
#include "core/logger.h"

#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <mstcpip.h>
#include <algorithm>
#include <chrono>
#include <climits>
#include <cstring>
#include <unordered_set>

namespace tetherxdr {

namespace {
// Bound known control messages before allocating their payload. Extensible
// messages retain their historical prefix compatibility within a small limit.
bool ValidControlLength(const PacketHeader& header) {
    const auto size = header.payload_size;
    switch (static_cast<PacketType>(header.type)) {
    case PacketType::HelloReq: return size >= sizeof(HelloReqPayload) && size <= 4096;
    case PacketType::ClientStats: return size >= offsetof(ClientStatsPayload, output_flags) && size <= 4096;
    case PacketType::InputPen: return size >= sizeof(PenEventPayload) && size <= 4096;
    case PacketType::InputTouch: return size >= sizeof(TouchBatchHeader) &&
        size <= sizeof(TouchBatchHeader) + 256 * sizeof(TouchPoint);
    case PacketType::InputKeyboard: return size <= kVirtualKeyboardKeyCount;
    case PacketType::InputText: return size <= kMaxInputTextBytes;
    case PacketType::InputReset:
    case PacketType::InputMouseRecenter:
    case PacketType::DisplayTargetsRequest:
    case PacketType::KeyframeReq:
    case PacketType::ClientBackground:
    case PacketType::HostDisconnectReq:
    case PacketType::WirelessPairingReq: return size == 0;
    case PacketType::InputMouse: return size == sizeof(MouseEventPayload);
    case PacketType::InputMouseRelative: return size == sizeof(MouseRelativePayload);
    case PacketType::CursorPresentation: return size == 1;
    case PacketType::InputMouseMode: return size == sizeof(MouseModePayload);
    case PacketType::InputMouseWheel: return size == sizeof(MouseWheelPayload);
    case PacketType::AudioPreference: return size == 1;
    case PacketType::SelectDisplayTarget: return size == sizeof(SelectDisplayTargetPayload);
    case PacketType::WiredBitrate: return size == sizeof(WiredBitratePayload);
    case PacketType::WirelessProfile: return size == sizeof(WirelessProfilePayload);
    case PacketType::Pong: return size >= sizeof(PingPongPayload) && size <= 4096;
    default: return true; // Unknown extensions retain the protocol-wide limit.
    }
}
} // namespace


WiredTransport::WiredTransport() {
    WSADATA wsa{};
    winsock_ok_ = WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
}

WiredTransport::~WiredTransport() {
    Disconnect();
    StopWireless();
    if (winsock_ok_) WSACleanup();
}

SOCKET WiredTransport::TryConnectTcpWithTimeout(const std::string& ip, uint16_t port, int timeoutMs) {
    if (ip.empty()) return INVALID_SOCKET;

    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return INVALID_SOCKET;

    u_long nonBlocking = 1;
    ioctlsocket(s, FIONBIO, &nonBlocking);

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (inet_pton(AF_INET, ip.c_str(), &addr.sin_addr) != 1) {
        closesocket(s);
        return INVALID_SOCKET;
    }

    int rc = connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    if (rc != 0) {
        int err = WSAGetLastError();
        if (err != WSAEWOULDBLOCK && err != WSAEINPROGRESS) {
            closesocket(s);
            return INVALID_SOCKET;
        }
        fd_set writeSet;
        FD_ZERO(&writeSet);
        FD_SET(s, &writeSet);
        timeval tv{};
        tv.tv_sec = timeoutMs / 1000;
        tv.tv_usec = (timeoutMs % 1000) * 1000;
        if (select(0, nullptr, &writeSet, nullptr, &tv) <= 0) {
            closesocket(s);
            return INVALID_SOCKET;
        }
        int soErr = 0;
        int optLen = sizeof(soErr);
        getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&soErr), &optLen);
        if (soErr != 0) {
            closesocket(s);
            return INVALID_SOCKET;
        }
    }

    nonBlocking = 0;
    ioctlsocket(s, FIONBIO, &nonBlocking);
    // Apply TCP liveness only to direct NIC connections, never to USBMux sockets.
    BOOL keepAlive = TRUE;
    setsockopt(s, SOL_SOCKET, SO_KEEPALIVE, reinterpret_cast<const char*>(&keepAlive), sizeof(keepAlive));
    tcp_keepalive keepAliveSettings{1, 8000, 2000};
    DWORD keepAliveBytes = 0;
    WSAIoctl(s, SIO_KEEPALIVE_VALS, &keepAliveSettings, sizeof(keepAliveSettings),
             nullptr, 0, &keepAliveBytes, nullptr, nullptr);


    BOOL nodelay = TRUE;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));
    int bufSize = 4 * 1024 * 1024;
    setsockopt(s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&bufSize), sizeof(bufSize));
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&bufSize), sizeof(bufSize));
    DWORD sendTimeoutMs = 1000;
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&sendTimeoutMs), sizeof(sendTimeoutMs));
    return s;
}

// Identify the specific transmitting interface of this established direct IPv4 socket.
bool QueryNicLinkRate(uint32_t interfaceIndex, uint32_t& rateMbps) {
    rateMbps = 0;
    if (interfaceIndex == 0) return false;
    MIB_IF_ROW2 row{};
    row.InterfaceIndex = interfaceIndex;
    if (GetIfEntry2(&row) != NO_ERROR || row.OperStatus != IfOperStatusUp ||
        row.TransmitLinkSpeed == 0 || row.TransmitLinkSpeed == UINT64_MAX) return false;
    const uint64_t mbps = row.TransmitLinkSpeed / 1000000ULL;
    if (mbps == 0 || mbps > UINT32_MAX) return false;
    rateMbps = static_cast<uint32_t>(mbps);
    return true;
}

static ULONG LocalEthernetIndex(SOCKET s) {
    sockaddr_in local{};
    int len = sizeof(local);
    if (getsockname(s, reinterpret_cast<sockaddr*>(&local), &len) != 0 || local.sin_family != AF_INET) return 0;
    ULONG size = 0;
    constexpr ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    if (GetAdaptersAddresses(AF_INET, flags, nullptr, nullptr, &size) != ERROR_BUFFER_OVERFLOW) return 0;
    std::vector<uint8_t> storage(size);
    auto adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(storage.data());
    if (GetAdaptersAddresses(AF_INET, flags, nullptr, adapters, &size) != NO_ERROR) return 0;
    ULONG index = 0;
    for (auto* a = adapters; a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->IfType != IF_TYPE_ETHERNET_CSMACD) continue;
        for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
            const auto addr = reinterpret_cast<const sockaddr_in*>(u->Address.lpSockaddr);
            if (!addr || addr->sin_family != AF_INET || addr->sin_addr.s_addr != local.sin_addr.s_addr) continue;
            if (index && index != a->IfIndex) return 0;
            index = a->IfIndex;
        }
    }
    return index;
}

SOCKET WiredTransport::TryConnectWiredNic(const std::string& manualIp, const std::vector<uint16_t>& ports) {
    if (!manualIp.empty()) {
        for (const auto port : ports) {
            SOCKET s = TryConnectTcpWithTimeout(manualIp, port, 120);
            if (s != INVALID_SOCKET) { active_port_.store(port); return s; }
        }
        return INVALID_SOCKET;
    }

    // Probe Apple USB-NCM / Thunderbolt Bridge / ICS common peer subnets on active wired Ethernet NICs
    ULONG bufLen = 15000;
    std::vector<uint8_t> buf(bufLen);
    auto* addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
    if (GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST, nullptr, addrs, &bufLen) == ERROR_BUFFER_OVERFLOW) {
        buf.resize(bufLen);
        addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
    }
    if (GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST, nullptr, addrs, &bufLen) != NO_ERROR) {
        return INVALID_SOCKET;
    }

    for (auto* a = addrs; a != nullptr; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp) continue;
        if (a->IfType != IF_TYPE_ETHERNET_CSMACD) continue;

        std::wstring desc(a->Description ? a->Description : L"");
        bool looksWiredPeer = (desc.find(L"Apple") != std::wstring::npos ||
                               desc.find(L"USB") != std::wstring::npos ||
                               desc.find(L"Thunderbolt") != std::wstring::npos ||
                               desc.find(L"NCM") != std::wstring::npos);
        if (!looksWiredPeer) continue;

        std::unordered_set<uint32_t> probedPeers;
        for (auto* ua = a->FirstUnicastAddress; ua != nullptr; ua = ua->Next) {
            if (ua->Address.lpSockaddr->sa_family != AF_INET) continue;
            auto* sin = reinterpret_cast<sockaddr_in*>(ua->Address.lpSockaddr);
            uint32_t ipHost = ntohl(sin->sin_addr.s_addr);
            const uint8_t prefix = ua->OnLinkPrefixLength;
            if (prefix == 0 || prefix > 30) continue;
            const uint32_t hostMask = (1u << (32 - prefix)) - 1u;
            const uint32_t subnet = ipHost & ~hostMask;
            // Apple USB-NCM and Windows ICS can assign .1 to either endpoint.
            // Probe a small set of likely host addresses, excluding our own.
            for (const uint32_t host : {1u, 2u, 3u, 4u, 254u}) {
                if (host > hostMask || host == (ipHost & hostMask)) continue;
                const uint32_t peer = subnet | host;
                if (!probedPeers.insert(peer).second) continue;
                in_addr peerAddr{};
                peerAddr.s_addr = htonl(peer);
                char ipStr[32]{};
                inet_ntop(AF_INET, &peerAddr, ipStr, sizeof(ipStr));
                if (ports.size() > 1) {
                    SOCKET rendezvous = TryConnectTcpWithTimeout(ipStr, kWiredPortRendezvousPort, 80);
                    if (rendezvous != INVALID_SOCKET) {
                        uint16_t servicePort = 0;
                        const bool found = QueryWiredServicePort(rendezvous, servicePort);
                        shutdown(rendezvous, SD_BOTH);
                        closesocket(rendezvous);
                        if (found) {
                            SOCKET service = TryConnectTcpWithTimeout(ipStr, servicePort, 80);
                            if (service != INVALID_SOCKET) {
                                active_port_.store(servicePort);
                                TXDR_LOG_INFO(std::string("Connected via Direct Wired NIC rendezvous: ") + ipStr + ":" + std::to_string(servicePort));
                                return service;
                            }
                        }
                    }
                }
                for (const auto port : ports) {
                    SOCKET s = TryConnectTcpWithTimeout(ipStr, port, 60);
                    if (s != INVALID_SOCKET) {
                        active_port_.store(port);
                        TXDR_LOG_INFO(std::string("Connected via Direct Wired NIC peer: ") + ipStr + ":" + std::to_string(port));
                        return s;
                    }
                }
            }
        }
    }
    return INVALID_SOCKET;
}

bool WiredTransport::Connect(const AppConfig& cfg, std::string& outActiveTransport, bool* usbDevicePresent,
                             int32_t* connectedUsbId, int32_t preferredUsbId) {
    if (usbDevicePresent) *usbDevicePresent = false;
    if (connectedUsbId) *connectedUsbId = 0;
    Disconnect();
    std::lock_guard<std::mutex> lifecycle(lifecycle_mu_);
    if (!winsock_ok_) return false;

    SOCKET s = INVALID_SOCKET;
    active_port_.store(0);
    outActiveTransport = "None";
    ActiveTransport type = ActiveTransport::None;
    // Keep older AppConfig callers that only set tcp_port working during migration.
    const uint16_t preferredPort = cfg.wired_preferred_port == kDefaultTcpPort &&
        cfg.tcp_port != kDefaultTcpPort ? cfg.tcp_port : cfg.wired_preferred_port;
    const auto ports = WiredPortCandidates(cfg.wired_auto_port, preferredPort);

    // Give an available wired listener priority over a queued wireless handshake.
    if (preferredUsbId == 0 &&
        (cfg.transport_mode == TransportMode::Auto || cfg.transport_mode == TransportMode::WiredNic)) {
        s = TryConnectWiredNic(cfg.wired_nic_ip, ports);
        if (s != INVALID_SOCKET) {
            outActiveTransport = "Wired NIC";
            type = ActiveTransport::WiredNic;
            active_nic_index_.store(LocalEthernetIndex(s));
        }
    }

    if (s == INVALID_SOCKET &&
        (cfg.transport_mode == TransportMode::Auto || cfg.transport_mode == TransportMode::UsbMuxOnly)) {
        auto devs = UsbMuxClient::ListUsbDevices();
        for (const auto& d : devs) {
            if (preferredUsbId != 0 && d.device_id != preferredUsbId) continue;
            if (usbDevicePresent) *usbDevicePresent = true;
            if (ports.size() > 1) {
                SOCKET rendezvous = UsbMuxClient::ConnectToDevicePort(d.device_id, kWiredPortRendezvousPort);
                if (rendezvous != INVALID_SOCKET) {
                    uint16_t servicePort = 0;
                    const bool found = QueryWiredServicePort(rendezvous, servicePort);
                    shutdown(rendezvous, SD_BOTH);
                    closesocket(rendezvous);
                    if (found) {
                        s = UsbMuxClient::ConnectToDevicePort(d.device_id, servicePort);
                        if (s != INVALID_SOCKET) {
                            active_port_.store(servicePort);
                            if (connectedUsbId) *connectedUsbId = d.device_id;
                            outActiveTransport = "USB usbmuxd";
                            type = ActiveTransport::Usb;
                            TXDR_LOG_INFO("Connected via USB port rendezvous on iPad port " + std::to_string(servicePort) + ".");
                            break;
                        }
                    }
                }
            }
            for (const auto port : ports) {
                s = UsbMuxClient::ConnectToDevicePort(d.device_id, port);
                if (s != INVALID_SOCKET) {
                    active_port_.store(port);
                    if (connectedUsbId) *connectedUsbId = d.device_id;
                    outActiveTransport = "USB usbmuxd";
                    type = ActiveTransport::Usb;
                    TXDR_LOG_INFO("Connected via USB usbmuxd tunnel on iPad port " + std::to_string(port) + ".");
                    break;
                }
            }
            if (s != INVALID_SOCKET) break;
        }
    }

#ifdef TETHERXDR_ENABLE_WEBRTC
    if (s == INVALID_SOCKET) {
        if (auto session = webrtc_host_.Poll(cfg.webrtc, cfg.wireless_pairing_key)) {
            type = session->Type();
            webrtc_on_link_.store(type == ActiveTransport::WebRtcDirect && session->IsOnLink());
            outActiveTransport = type == ActiveTransport::WebRtcDirect ? "WebRTC Direct" :
                type == ActiveTransport::WebRtcRelay ? "WebRTC TURN" : "WebRTC";
            wireless_acceptor_.Stop();
            {
                std::lock_guard<std::mutex> sendLock(send_mu_);
                webrtc_session_ = session;
                active_type_.store(type);
                connected_.store(true);
            }
            recv_thread_ = std::thread(&WiredTransport::ReceiveWebRtc, this, session);
            TXDR_LOG_INFO("Authenticated iPad over " + outActiveTransport + ".");
            return true;
        }
    }
#endif
    auto wireless = std::unique_ptr<WirelessCrypto>{};
    if (s == INVALID_SOCKET) {
        bool viaRelay = false;
        s = wireless_acceptor_.Poll(cfg.wireless_pairing_key, cfg.wireless_relay, wireless, viaRelay);
        if (s != INVALID_SOCKET) {
            type = viaRelay ? ActiveTransport::WirelessRelay : ActiveTransport::WirelessDirect;
            outActiveTransport = viaRelay ? "Wireless Relay" : IsTailscaleConnection(s) ? "Tailscale" : "Wireless Direct";
            TXDR_LOG_INFO("Authenticated iPad over " + outActiveTransport + ".");
        }
    } else {
        wireless_acceptor_.Stop();
    }
    if (s == INVALID_SOCKET) {
        return false;
    }
#ifdef TETHERXDR_ENABLE_WEBRTC
    webrtc_host_.Stop();
#endif

    {
        std::lock_guard<std::mutex> sendLock(send_mu_);
        std::lock_guard<std::mutex> socketLock(socket_mu_);
        sock_ = s;
        wireless_crypto_ = std::move(wireless);
        usb_waiting_since_us_.store(0);
        last_usb_ping_us_ = 0;
        active_type_.store(type);
        connected_.store(true);
    }
    recv_thread_ = std::thread(&WiredTransport::RecvLoop, this, s);
    return true;
}

void WiredTransport::StopWireless() {
    wireless_acceptor_.Stop();
#ifdef TETHERXDR_ENABLE_WEBRTC
    webrtc_host_.Stop();
#endif
}

void WiredTransport::Disconnect() {
    std::lock_guard<std::mutex> lifecycle(lifecycle_mu_);
    bool wasConnected = connected_.exchange(false);
    active_nic_index_.store(0);
    active_port_.store(0);
    {
        std::lock_guard<std::mutex> socketLock(socket_mu_);
        if (sock_ != INVALID_SOCKET) shutdown(sock_, SD_BOTH);
    }
#ifdef TETHERXDR_ENABLE_WEBRTC
    std::shared_ptr<WebRtcSession> rtcSession;
#endif
    {
        std::lock_guard<std::mutex> sendLock(send_mu_);
#ifdef TETHERXDR_ENABLE_WEBRTC
        rtcSession = std::move(webrtc_session_);
#endif
        std::lock_guard<std::mutex> socketLock(socket_mu_);
        if (sock_ != INVALID_SOCKET) {
            shutdown(sock_, SD_BOTH);
            closesocket(sock_);
            sock_ = INVALID_SOCKET;
        }
    }
#ifdef TETHERXDR_ENABLE_WEBRTC
    if (rtcSession) rtcSession->Close();
#endif
    if (recv_thread_.joinable()) {
        // The receive callback never owns lifecycle operations; external Stop/Connect
        // can safely wait for it to observe shutdown and exit.
        if (std::this_thread::get_id() != recv_thread_.get_id()) recv_thread_.join();
    }
    {
        std::lock_guard<std::mutex> sendLock(send_mu_);
        wireless_crypto_.reset();
        active_type_.store(ActiveTransport::None);
        webrtc_on_link_.store(false);
    }
    if (wasConnected) {
        TXDR_LOG_INFO("WiredTransport disconnected.");
    }
}

void WiredTransport::BreakSocketLocked() {
    connected_.store(false);
    if (sock_ != INVALID_SOCKET) shutdown(sock_, SD_BOTH);
}

bool WiredTransport::SendBuffersLocked(WSABUF* buffers, DWORD count, DWORD expected) {
    if (wireless_crypto_) {
        wireless_send_buffer_.clear();
        wireless_send_buffer_.reserve(expected);
        for (DWORD i = 0; i < count; ++i) {
            const auto* first = reinterpret_cast<const uint8_t*>(buffers[i].buf);
            if (buffers[i].len) wireless_send_buffer_.insert(wireless_send_buffer_.end(), first, first + buffers[i].len);
        }
        if (wireless_crypto_->Send(sock_, wireless_send_buffer_)) return true;
        BreakSocketLocked();
        return false;
    }
    DWORD remaining = expected;
    DWORD index = 0;
    while (remaining && index < count) {
        DWORD sent = 0;
        if (WSASend(sock_, buffers + index, count - index, &sent, 0, nullptr, nullptr) != 0 || sent == 0) {
            BreakSocketLocked();
            return false;
        }
        remaining -= sent;
        while (sent && index < count) {
            if (sent >= buffers[index].len) {
                sent -= buffers[index].len;
                ++index;
            } else {
                buffers[index].buf += sent;
                buffers[index].len -= sent;
                sent = 0;
            }
        }
    }
    if (remaining != 0) { BreakSocketLocked(); return false; }
    return true;
}

bool WiredTransport::SendPacket(PacketType type, const void* payload, uint32_t payloadSize, uint32_t flags) {
    std::lock_guard<std::mutex> lk(send_mu_);
    if (!connected_.load() || payloadSize > 16u * 1024u * 1024u || (payloadSize && !payload)) return false;

    PacketHeader hdr{};
    hdr.magic = kProtocolMagic;
    hdr.version = kProtocolVersion;
    hdr.type = static_cast<uint16_t>(type);
    hdr.flags = flags;
    hdr.payload_size = payloadSize;
    hdr.seq_id = send_seq_.fetch_add(1);
    hdr.timestamp_us = MonotonicClock::NowMicros();
#ifdef TETHERXDR_ENABLE_WEBRTC
    if (webrtc_session_) return webrtc_session_->Send(hdr, payload);
#endif
    if (sock_ == INVALID_SOCKET) return false;

    if (type == PacketType::Ping && active_type_.load() == ActiveTransport::Usb) {
        // The local Apple service can keep accepting writes after the iPad is
        // gone. Reuse the engine's 0.5-2 s pings rather than timing out recv()
        // on an idle stream. A long pause in the sender (e.g. host sleep)
        // starts a fresh window, so the first ping after resume is always sent.
        constexpr uint64_t kMaxPingGapUs = 4'000'000;
        constexpr uint64_t kUsbSilenceUs = 8'000'000;
        const uint64_t now = hdr.timestamp_us;
        uint64_t first = usb_waiting_since_us_.load();
        if (!first || now < last_usb_ping_us_ || now - last_usb_ping_us_ > kMaxPingGapUs) {
            usb_waiting_since_us_.store(now);
        } else if (now - first >= kUsbSilenceUs &&
                   usb_waiting_since_us_.compare_exchange_strong(first, 0)) {
            TXDR_LOG_WARN("USB tunnel unresponsive for 8 s despite pings; reconnecting.");
            BreakSocketLocked();
            return false;
        }
        last_usb_ping_us_ = now;
    }

    WSABUF bufs[2];
    DWORD bufCount = 1;
    bufs[0].buf = reinterpret_cast<CHAR*>(&hdr);
    bufs[0].len = sizeof(hdr);
    if (payload && payloadSize > 0) {
        bufs[1].buf = reinterpret_cast<CHAR*>(const_cast<void*>(payload));
        bufs[1].len = payloadSize;
        bufCount = 2;
    }

    return SendBuffersLocked(bufs, bufCount, static_cast<DWORD>(sizeof(hdr)) + payloadSize);
}

bool WiredTransport::SendVideoFrame(const VideoFrameMeta& meta, const uint8_t* bitstream, uint32_t bitstreamSize) {
    std::lock_guard<std::mutex> lk(send_mu_);
    if (!connected_.load() || bitstreamSize == 0 || !bitstream ||
        bitstreamSize > 16u * 1024u * 1024u - sizeof(VideoFrameMeta)) return false;
#ifdef TETHERXDR_ENABLE_WEBRTC
    if (webrtc_session_) return webrtc_session_->SendVideo(meta, bitstream, bitstreamSize);
#endif
    if (sock_ == INVALID_SOCKET) return false;

    VideoFrameMeta stamped = meta;
    stamped.send_qpc_us = MonotonicClock::NowMicros();

    PacketHeader hdr{};
    hdr.magic = kProtocolMagic;
    hdr.version = kProtocolVersion;
    hdr.type = static_cast<uint16_t>(PacketType::VideoFrame);
    hdr.flags = 0;
    hdr.payload_size = static_cast<uint32_t>(sizeof(VideoFrameMeta) + bitstreamSize);
    hdr.seq_id = send_seq_.fetch_add(1);
    hdr.timestamp_us = stamped.send_qpc_us;

    WSABUF bufs[3];
    bufs[0].buf = reinterpret_cast<CHAR*>(&hdr);
    bufs[0].len = sizeof(hdr);
    bufs[1].buf = reinterpret_cast<CHAR*>(&stamped);
    bufs[1].len = sizeof(stamped);
    bufs[2].buf = reinterpret_cast<CHAR*>(const_cast<uint8_t*>(bitstream));
    bufs[2].len = bitstreamSize;

    return SendBuffersLocked(bufs, 3, static_cast<DWORD>(sizeof(hdr) + sizeof(stamped) + bitstreamSize));
}

bool WiredTransport::SendAudioPacket(const AudioPacketMeta& meta, const uint8_t* pcm, uint32_t pcmSize) {
    std::lock_guard<std::mutex> lk(send_mu_);
    if (!connected_.load() || sock_ == INVALID_SOCKET || (pcmSize && !pcm) ||
        pcmSize > 16u * 1024u * 1024u - sizeof(AudioPacketMeta)) return false;

    PacketHeader hdr{};
    hdr.magic = kProtocolMagic;
    hdr.version = kProtocolVersion;
    hdr.type = static_cast<uint16_t>(PacketType::AudioPacket);
    hdr.flags = 0;
    hdr.payload_size = static_cast<uint32_t>(sizeof(AudioPacketMeta) + pcmSize);
    hdr.seq_id = send_seq_.fetch_add(1);
    hdr.timestamp_us = MonotonicClock::NowMicros();

    WSABUF bufs[3];
    bufs[0].buf = reinterpret_cast<CHAR*>(&hdr);
    bufs[0].len = sizeof(hdr);
    bufs[1].buf = reinterpret_cast<CHAR*>(const_cast<AudioPacketMeta*>(&meta));
    bufs[1].len = sizeof(meta);
    bufs[2].buf = reinterpret_cast<CHAR*>(const_cast<uint8_t*>(pcm));
    bufs[2].len = pcmSize;

    return SendBuffersLocked(bufs, 3, static_cast<DWORD>(sizeof(hdr) + sizeof(meta) + pcmSize));
}

bool WiredTransport::SendPing(uint64_t hostSendUs) {
    PingPongPayload p{};
    p.host_send_us = hostSendUs ? hostSendUs : MonotonicClock::NowMicros();
    return SendPacket(PacketType::Ping, &p, sizeof(p));
}

void WiredTransport::SetWirelessTcpBitrate(uint32_t mbps) {
    std::lock_guard<std::mutex> lock(send_mu_);
    const auto type = active_type_.load();
    if (!connected_.load() || sock_ == INVALID_SOCKET ||
        (type != ActiveTransport::WirelessDirect && type != ActiveTransport::WirelessRelay)) return;
    // Preserve the original queue depth for existing profiles. Above 80 Mbps,
    // budget 20 ms on a LAN and 100 ms for relays or Tailscale.
    const bool relay = type == ActiveTransport::WirelessRelay;
    const bool tailnet = !relay && IsTailscaleConnection(sock_);
    const int defaultBytes = tailnet ? 1024 * 1024 : 128 * 1024;
    const int bytes = mbps > 80 ? static_cast<int>(mbps) * (relay || tailnet ? 12500 : 2500)
                                : defaultBytes;
    setsockopt(sock_, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&bytes), sizeof(bytes));
}

bool WiredTransport::QueryWirelessTcpStats(WirelessTcpStats& out) {
    std::lock_guard<std::mutex> lock(send_mu_);
    const auto type = active_type_.load();
    if (!connected_.load() || sock_ == INVALID_SOCKET ||
        (type != ActiveTransport::WirelessDirect && type != ActiveTransport::WirelessRelay)) return false;

    DWORD version = 0;
    TCP_INFO_v0 info{};
    DWORD returned = 0;
    if (WSAIoctl(sock_, SIO_TCP_INFO, &version, sizeof(version), &info, sizeof(info),
                 &returned, nullptr, nullptr) != 0 || returned < sizeof(info)) return false;
    out.connection_time_ms = info.ConnectionTimeMs;
    out.bytes_out = info.BytesOut;
    out.bytes_retrans = info.BytesRetrans;
    return true;
}

bool WiredTransport::SupportsHighRateWebRtcVideo() {
#ifdef TETHERXDR_ENABLE_WEBRTC
    std::lock_guard lock(send_mu_);
    return webrtc_session_ && webrtc_session_->SupportsHighRateVideo();
#else
    return false;
#endif
}

void WiredTransport::SetWebRtcImmediatePlayout(bool enabled) {
#ifdef TETHERXDR_ENABLE_WEBRTC
    std::lock_guard lock(send_mu_);
    if (webrtc_session_) webrtc_session_->SetImmediatePlayout(enabled);
#else
    (void)enabled;
#endif
}

bool WiredTransport::ConsumeWebRtcKeyframeRequest() {
#ifdef TETHERXDR_ENABLE_WEBRTC
    std::lock_guard lock(send_mu_);
    return webrtc_session_ && webrtc_session_->ConsumeKeyframeRequest();
#else
    return false;
#endif
}

#ifdef TETHERXDR_ENABLE_WEBRTC
void WiredTransport::ReceiveWebRtc(const std::shared_ptr<WebRtcSession>& session) {
    static const bool traceInput = [] {
        wchar_t value[2]{};
        return GetEnvironmentVariableW(L"TETHERXDR_INPUT_TRACE", value, _countof(value)) != 0;
    }();
    PacketHeader header{};
    std::vector<uint8_t> payload;
    auto reportStart = std::chrono::steady_clock::now();
    uint64_t inputPackets = 0;
    uint64_t queueWaitTotalUs = 0;
    uint64_t queueWaitMaxUs = 0;
    uint64_t dispatchTotalUs = 0;
    uint64_t dispatchMaxUs = 0;
    uint64_t mousePackets = 0, keyboardPackets = 0;
    while (connected_.load()) {
        uint64_t queueWaitUs = 0;
        if (!session->Receive(header, payload, traceInput ? &queueWaitUs : nullptr)) break;
        if (on_packet_) {
            const auto type = static_cast<PacketType>(header.type);
            if (type == PacketType::InputMouse || type == PacketType::InputMouseRelative ||
                type == PacketType::InputMouseWheel) ++mousePackets;
            if (type == PacketType::InputKeyboard) ++keyboardPackets;
            const bool inputPacket = header.type == static_cast<uint16_t>(PacketType::InputPen) ||
                                     header.type == static_cast<uint16_t>(PacketType::InputTouch) ||
                                     type == PacketType::InputMouse || type == PacketType::InputMouseRelative ||
                                     type == PacketType::InputKeyboard || type == PacketType::InputMouseWheel;
            const auto dispatchStart = traceInput && inputPacket ? std::chrono::steady_clock::now()
                                                                  : std::chrono::steady_clock::time_point{};
            on_packet_(header, payload);
            if (traceInput && inputPacket) {
                const auto dispatchUs = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now() - dispatchStart).count());
                ++inputPackets;
                queueWaitTotalUs += queueWaitUs;
                queueWaitMaxUs = std::max(queueWaitMaxUs, queueWaitUs);
                dispatchTotalUs += dispatchUs;
                dispatchMaxUs = std::max(dispatchMaxUs, dispatchUs);
                const auto now = std::chrono::steady_clock::now();
                if (now - reportStart >= std::chrono::seconds(1)) {
                    TXDR_LOG_INFO("[input-latency] WebRTC pointer count=" + std::to_string(inputPackets) +
                                  " queue_avg_ms=" + std::to_string(static_cast<double>(queueWaitTotalUs) / inputPackets / 1000.0) +
                                  " queue_max_ms=" + std::to_string(static_cast<double>(queueWaitMaxUs) / 1000.0) +
                                  " dispatch_avg_ms=" + std::to_string(static_cast<double>(dispatchTotalUs) / inputPackets / 1000.0) +
                                  " dispatch_max_ms=" + std::to_string(static_cast<double>(dispatchMaxUs) / 1000.0));
                    reportStart = now;
                    inputPackets = queueWaitTotalUs = queueWaitMaxUs = dispatchTotalUs = dispatchMaxUs = 0;
                }
            }
        }
    }
    const bool trigger = connected_.exchange(false);
    TXDR_LOG_INFO("WebRTC input packets: mouse=" + std::to_string(mousePackets) +
                  ", keyboard=" + std::to_string(keyboardPackets));
    session->Close();
    if (trigger && on_disconnect_) on_disconnect_();
}
#endif

void WiredTransport::RecvLoop(SOCKET socket) {
    auto recvExact = [&](void* dst, size_t len) -> bool {
        char* p = reinterpret_cast<char*>(dst);
        size_t got = 0;
        while (got < len && connected_.load()) {
            int r = recv(socket, p + got, static_cast<int>(std::min<size_t>(len - got, INT_MAX)), 0);
            if (r <= 0) return false;
            got += static_cast<size_t>(r);
        }
        return got == len;
    };

    std::vector<uint8_t> record;
    std::vector<uint8_t> payload;
    while (connected_.load()) {
        PacketHeader hdr{};
        if (wireless_crypto_) {
            if (!wireless_crypto_->Receive(socket, record) || record.size() < sizeof(hdr)) break;
            std::memcpy(&hdr, record.data(), sizeof(hdr));
        } else if (!recvExact(&hdr, sizeof(hdr))) break;
        if (hdr.magic != kProtocolMagic || hdr.version != kProtocolVersion ||
            hdr.payload_size > 16 * 1024 * 1024 || !ValidControlLength(hdr)) break;
        if (wireless_crypto_) {
            if (hdr.payload_size != record.size() - sizeof(hdr)) break;
            payload.assign(record.begin() + sizeof(hdr), record.end());
        } else {
            payload.resize(hdr.payload_size);
            if (hdr.payload_size > 0 && !recvExact(payload.data(), hdr.payload_size)) break;
        }

        // Any complete protocol packet proves the return path works, even
        // when an individual Pong was delayed or its timestamp was stale.
        if (active_type_.load() == ActiveTransport::Usb) usb_waiting_since_us_.store(0);
        if (on_packet_) {
            on_packet_(hdr, payload);
        }
    }

    bool trigger = connected_.exchange(false);
    // The receive side owns the socket after a peer close or protocol error.
    // Retire it here instead of waiting for the engine's next polling iteration
    // to call Disconnect(). Disconnect() serializes socket ownership with
    // send_mu_, so this is safe when a local shutdown caused recv() to return.
    {
        std::lock_guard<std::mutex> sendLock(send_mu_);
        std::lock_guard<std::mutex> socketLock(socket_mu_);
        if (sock_ == socket) {
            shutdown(sock_, SD_BOTH);
            closesocket(sock_);
            sock_ = INVALID_SOCKET;
        }
    }
    if (trigger && on_disconnect_) {
        on_disconnect_();
    }
}

} // namespace tetherxdr

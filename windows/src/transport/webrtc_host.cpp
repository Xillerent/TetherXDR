#include <cmath>
#include "transport/webrtc_host.h"
#include "transport/webrtc_control.h"
#include "transport/webrtc_path_fallback.h"
#include "transport/wireless_crypto.h"

#include "core/logger.h"

#include <rtc/rtc.hpp>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <winhttp.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <optional>
#include <stdexcept>
#include <utility>

namespace tetherxdr {
namespace {

using namespace std::chrono_literals;
constexpr size_t kMessageLimit = 60 * 1024;
constexpr size_t kQueueLimit = 256 * 1024;
constexpr size_t kSdpLimit = 256 * 1024;
constexpr std::string_view kRoomLabel = "TetherXDR WebRTC room v1";
constexpr uint8_t kH264PayloadType = 102;
constexpr uint8_t kPlayoutDelayExtId = 3;
constexpr auto kPlayoutDelayUri = "http://www.webrtc.org/experiments/rtp-hdrext/playout-delay";

bool InputTraceEnabled() {
    static const bool enabled = [] {
        wchar_t value[2]{};
        return GetEnvironmentVariableW(L"TETHERXDR_INPUT_TRACE", value, _countof(value)) != 0;
    }();
    return enabled;
}

bool SupportsPlayoutDelay(const rtc::Description& answer) {
    for (int index = 0; index < answer.mediaCount(); ++index) {
        const auto entry = answer.media(index);
        const auto media = std::get_if<const rtc::Description::Media*>(&entry);
        if (!media || (*media)->type() != "video") continue;
        const auto* extension = (*media)->extMap(kPlayoutDelayExtId);
        return extension && extension->uri == kPlayoutDelayUri &&
            extension->direction != rtc::Description::Direction::SendOnly &&
            extension->direction != rtc::Description::Direction::Inactive;
    }
    return false;
}

bool SupportsH264Level52(const rtc::Description& answer) {
    for (int index = 0; index < answer.mediaCount(); ++index) {
        const auto entry = answer.media(index);
        const auto media = std::get_if<const rtc::Description::Media*>(&entry);
        if (!media || (*media)->type() != "video") continue;
        const auto* codec = (*media)->rtpMap(kH264PayloadType);
        if (!codec) continue;
        for (const auto& fmtp : codec->fmtps) {
            if (fmtp.find("profile-level-id=42e034") != std::string::npos) return true;
        }
    }
    return false;
}

class HttpHandle {
public:
    explicit HttpHandle(HINTERNET handle = nullptr) : handle_(handle) {}
    ~HttpHandle() { if (handle_) WinHttpCloseHandle(handle_); }
    HttpHandle(const HttpHandle&) = delete;
    HttpHandle& operator=(const HttpHandle&) = delete;
    HINTERNET Get() const { return handle_; }

private:
    HINTERNET handle_;
};

struct Endpoint {
    std::wstring host;
    std::wstring path;
    INTERNET_PORT port;
    bool secure;
};

// HTTP is for a loopback or private IPv4 development server.
bool IsPrivateHost(const std::wstring& host) {
    if (host == L"localhost" || host == L"127.0.0.1") return true;
    IN_ADDR address{};
    if (InetPtonW(AF_INET, host.c_str(), &address) != 1) return false;
    const auto ip = ntohl(address.S_un.S_addr);
    return (ip >> 24) == 10 || (ip >> 20) == 0xac1 || (ip >> 16) == 0xc0a8;
}

std::optional<Endpoint> ParseEndpoint(std::string_view url) {
    if (url.empty() || url.size() > 512 || url.find_first_of("?#\\\r\n\t ") != std::string_view::npos ||
        !std::all_of(url.begin(), url.end(), [](unsigned char c) { return c >= 0x21 && c <= 0x7e; })) return std::nullopt;
    const std::wstring wide(url.begin(), url.end());
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwUserNameLength =
        parts.dwPasswordLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(wide.c_str(), 0, ICU_REJECT_USERPWD, &parts) || !parts.dwHostNameLength ||
        parts.dwUserNameLength || parts.dwPasswordLength) return std::nullopt;
    const bool secure = parts.nScheme == INTERNET_SCHEME_HTTPS;
    std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    if (!secure && (parts.nScheme != INTERNET_SCHEME_HTTP || !IsPrivateHost(host))) return std::nullopt;
    std::wstring path;
    if (parts.dwUrlPathLength) path.assign(parts.lpszUrlPath, parts.dwUrlPathLength);
    while (!path.empty() && path.back() == L'/') path.pop_back();
    return Endpoint{std::move(host), std::move(path), parts.nPort, secure};
}

struct HttpReply {
    DWORD status = 0;
    std::string body;
};

class Rendezvous {
public:
    Rendezvous(Endpoint endpoint, std::string room)
        : endpoint_(std::move(endpoint)),
          path_(endpoint_.path + L"/v1/rooms/" + std::wstring(room.begin(), room.end())),
          http_(WinHttpOpen(L"TetherXDR WebRTC", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                            WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)),
          connection_(http_.Get() ? WinHttpConnect(http_.Get(), endpoint_.host.c_str(), endpoint_.port, 0) : nullptr) {
        if (http_.Get()) WinHttpSetTimeouts(http_.Get(), 2000, 2500, 2500, 2500);
    }

    HttpReply Request(const wchar_t* method, const std::wstring& path, const std::string& body = {}) {
        if (!connection_.Get()) return {};
        HttpHandle request(WinHttpOpenRequest(connection_.Get(), method, (path_ + path).c_str(),
                                             nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                             WINHTTP_FLAG_REFRESH | (endpoint_.secure ? WINHTTP_FLAG_SECURE : 0)));
        if (!request.Get()) return {};
        DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        if (!WinHttpSetOption(request.Get(), WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof(redirect))) return {};
        const DWORD size = static_cast<DWORD>(body.size());
        if (!WinHttpSendRequest(request.Get(), L"Content-Type: application/octet-stream\r\n",
                                static_cast<DWORD>(-1), size ? const_cast<char*>(body.data()) : nullptr, size, size, 0) ||
            !WinHttpReceiveResponse(request.Get(), nullptr)) return {};
        HttpReply reply;
        DWORD statusSize = sizeof(reply.status);
        if (!WinHttpQueryHeaders(request.Get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                 WINHTTP_HEADER_NAME_BY_INDEX, &reply.status, &statusSize, WINHTTP_NO_HEADER_INDEX)) return {};
        if (reply.status != 200) return reply;
        char buffer[4096];
        DWORD read = 0;
        while (WinHttpReadData(request.Get(), buffer, sizeof(buffer), &read)) {
            if (read == 0) return reply;
            if (reply.body.size() + read > kSdpLimit) return {};
            reply.body.append(buffer, read);
        }
        return {};
    }

private:
    Endpoint endpoint_;
    std::wstring path_;
    HttpHandle http_;
    HttpHandle connection_;
};

std::string SignalInput(const std::string& id, std::string_view kind, std::string_view sdp) {
    std::string input = "TetherXDR WebRTC signal v1\n" + id + "\n";
    return input.append(kind).append("\n").append(sdp);
}

std::string SignOffer(const std::string& key, const std::string& id, const std::string& sdp) {
    const auto mac = WirelessCrypto::PairingHmac(key, SignalInput(id, "offer", sdp));
    return mac.empty() ? std::string{} : "v1\n" + mac + "\n" + sdp;
}

std::optional<std::string> VerifyAnswer(const std::string& key, const std::string& id, const std::string& body) {
    constexpr size_t sdpStart = 3 + 64 + 1;
    if (body.size() <= sdpStart || !body.starts_with("v1\n") || body[sdpStart - 1] != '\n') return std::nullopt;
    const std::string_view envelope(body);
    const auto sdp = envelope.substr(sdpStart);
    if (!sdp.starts_with("v=0") ||
        !WirelessCrypto::VerifyPairingHmac(key, SignalInput(id, "answer", sdp), envelope.substr(3, 64))) return std::nullopt;
    return std::string(sdp);
}

rtc::Configuration PeerConfig(const WebRtcConfig& config) {
    rtc::Configuration peer;
    peer.disableAutoNegotiation = true;
    peer.maxMessageSize = kMessageLimit;
    peer.mtu = 1200;
    if (!config.bind_ipv4.empty()) {
        IN_ADDR address{};
        if (InetPtonA(AF_INET, config.bind_ipv4.c_str(), &address) != 1 ||
            address.S_un.S_addr == INADDR_ANY || address.S_un.S_addr == INADDR_BROADCAST ||
            (ntohl(address.S_un.S_addr) >> 28) >= 14) {
            throw std::invalid_argument("Invalid local WebRTC IPv4 address");
        }
        if ((ntohl(address.S_un.S_addr) >> 16) == 0xa9feu || (ntohl(address.S_un.S_addr) >> 24) == 127u)
            throw std::invalid_argument("WebRTC requires a routable local interface");
        peer.bindAddress = config.bind_ipv4;
    }
    if (!config.stun_url.empty() && !config.relay_only) {
        rtc::IceServer stun(config.stun_url);
        if (stun.type != rtc::IceServer::Type::Stun) throw std::invalid_argument("Invalid STUN URL");
        peer.iceServers.push_back(std::move(stun));
    }
    if (!config.turn_url.empty()) {
        rtc::IceServer turn(config.turn_url);
        if (turn.type != rtc::IceServer::Type::Turn || turn.relayType != rtc::IceServer::RelayType::TurnUdp ||
            config.turn_user.empty() || config.turn_password.empty()) throw std::invalid_argument("Invalid TURN/UDP setup");
        turn.username = config.turn_user;
        turn.password = config.turn_password;
        peer.iceServers.push_back(std::move(turn));
    } else if (config.relay_only) {
        throw std::invalid_argument("Relay requires TURN");
    }
    if (config.relay_only) peer.iceTransportPolicy = rtc::TransportPolicy::Relay;
    return peer;
}

bool WaitStep(std::stop_token stop, std::chrono::milliseconds delay) {
    std::mutex mu;
    std::condition_variable_any cv;
    std::unique_lock lock(mu);
    cv.wait_for(lock, stop, delay, [] { return false; });
    return !stop.stop_requested();
}

} // namespace

struct WebRtcSession::Impl : std::enable_shared_from_this<Impl> {
    explicit Impl(rtc::Configuration peerConfig)
        : peer(std::make_shared<rtc::PeerConnection>(std::move(peerConfig))) {}

    void Start() {
        constexpr uint32_t ssrc = 0x54584452; // per isolated PeerConnection
        rtc::Description::Video media("video", rtc::Description::Direction::SendOnly);
        media.addH264Codec(kH264PayloadType, "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42e034");
        media.addExtMap({kPlayoutDelayExtId, kPlayoutDelayUri});
        media.addSSRC(ssrc, "TetherXDR", "tetherxdr", "display");
        video = peer->addTrack(media);
        rtp = std::make_shared<rtc::RtpPacketizationConfig>(ssrc, "TetherXDR", kH264PayloadType,
                                                            rtc::H264RtpPacketizer::ClockRate);
        auto packetizer = std::make_shared<rtc::H264RtpPacketizer>(rtc::NalUnit::Separator::StartSequence, rtp, 1100);
        packetizer->addToChain(std::make_shared<rtc::RtcpSrReporter>(rtp));
        // At 200 Mb/s, 2048 packets cover only about 90 ms of video.
        // Keep a bounded retransmission history covering roughly 360 ms.
        packetizer->addToChain(std::make_shared<rtc::RtcpNackResponder>(8192));
        const auto weak = weak_from_this();
        packetizer->addToChain(std::make_shared<rtc::PliHandler>([weak] {
            if (auto self = weak.lock()) self->keyframe.store(true);
        }));
        video->setMediaHandler(packetizer);
        control = peer->createDataChannel("txdr-control");
        control->onMessage([weak](rtc::binary bytes) {
            if (auto self = weak.lock()) self->Enqueue(std::move(bytes));
        }, nullptr);
        control->onClosed([weak] {
            if (auto self = weak.lock()) self->SignalClosed("data channel closed");
        });
        peer->onStateChange([weak](rtc::PeerConnection::State state) {
            if (state == rtc::PeerConnection::State::Failed || state == rtc::PeerConnection::State::Closed ||
                state == rtc::PeerConnection::State::Disconnected) {
                if (auto self = weak.lock()) self->SignalClosed(
                    state == rtc::PeerConnection::State::Failed ? "peer failed" :
                    state == rtc::PeerConnection::State::Disconnected ? "peer disconnected" : "peer closed");
            }
        });
        peer->setLocalDescription(rtc::Description::Type::Offer);
    }

    void Enqueue(rtc::binary bytes) {
        const auto enqueuedAt = InputTraceEnabled() ? std::chrono::steady_clock::now()
                                                    : std::chrono::steady_clock::time_point{};
        std::unique_lock lock(mu);
        if (closed.load()) return;
        if (bytes.size() < sizeof(PacketHeader) || bytes.size() > kMessageLimit) {
            lock.unlock();
            SignalClosed("invalid control packet size");
            return;
        }
        health.Received();
        if (packets.size() >= 24 && MergeQueuedMouseDelta(packets.back().bytes, bytes)) {
            packets.back() = QueuedPacket{std::move(bytes), enqueuedAt};
            return;
        }
        // Replace only adjacent absolute motion with unchanged buttons.
        // Button transitions, relative deltas and control packets remain ordered.
        if (!packets.empty() && bytes.size() == sizeof(PacketHeader) + sizeof(MouseEventPayload) &&
            packets.back().bytes.size() == bytes.size()) {
            PacketHeader current{}, previous{};
            MouseEventPayload next{}, prior{};
            std::memcpy(&current, bytes.data(), sizeof(current));
            std::memcpy(&previous, packets.back().bytes.data(), sizeof(previous));
            std::memcpy(&next, bytes.data() + sizeof(current), sizeof(next));
            std::memcpy(&prior, packets.back().bytes.data() + sizeof(previous), sizeof(prior));
            if (current.magic == kProtocolMagic && previous.magic == kProtocolMagic &&
                current.version == kProtocolVersion && previous.version == kProtocolVersion &&
                current.payload_size == sizeof(next) && previous.payload_size == sizeof(prior) &&
                current.type == static_cast<uint16_t>(PacketType::InputMouse) &&
                previous.type == current.type && next.buttons == prior.buttons &&
                std::isfinite(next.x) && std::isfinite(next.y) &&
                std::isfinite(prior.x) && std::isfinite(prior.y)) {
                packets.back() = QueuedPacket{std::move(bytes), enqueuedAt};
                return;
            }
        }
        if (queued + bytes.size() > kQueueLimit || packets.size() >= 256) {
            lock.unlock();
            SignalClosed("receive queue full");
            return;
        }
        queued += bytes.size();
        packets.push_back(QueuedPacket{std::move(bytes), enqueuedAt});
        cv.notify_one();
    }

    bool Stalled() {
        std::lock_guard lock(mu);
        return !closed.load() && health.Stalled(std::chrono::steady_clock::now());
    }

    void SignalClosed(const char* reason = nullptr, bool requireStalled = false) {
        size_t depth;
        {
            std::lock_guard lock(mu);
            if (requireStalled && !health.Stalled(std::chrono::steady_clock::now())) return;
            if (closed.load()) return;
            transportLost.store(reason != nullptr);
            closed.store(true);
            depth = packets.size();
            cv.notify_all();
        }
        if (reason) TXDR_LOG_INFO(std::string("WebRTC ended: ") + reason +
                                  ", pending packets=" + std::to_string(depth));
    }

    std::shared_ptr<rtc::PeerConnection> peer;
    std::shared_ptr<rtc::Track> video;
    std::shared_ptr<rtc::RtpPacketizationConfig> rtp;
    std::shared_ptr<rtc::DataChannel> control;
    std::atomic<bool> closed{false};
    std::atomic<bool> transportLost{false};
    std::atomic<bool> closing{false};
    std::atomic<bool> keyframe{false};
    std::chrono::steady_clock::time_point last_keyframe_request{}; // Engine thread.
    bool high_rate_video = false; // Written before the session is published.
    std::mutex mu;
    std::condition_variable cv;
    WebRtcControlHealth health;
    struct QueuedPacket {
        rtc::binary bytes;
        std::chrono::steady_clock::time_point enqueued_at;
    };
    std::deque<QueuedPacket> packets;
    size_t queued = 0;
    bool video_open_seen = false; // protected by WiredTransport's send lock
    uint64_t first_capture = 0; // protected by WiredTransport's send lock
};

WebRtcSession::WebRtcSession(std::shared_ptr<Impl> state) : impl_(std::move(state)) {}
WebRtcSession::~WebRtcSession() { Close(); }

void WebRtcSession::Close() {
    impl_->SignalClosed();
    if (!impl_->closing.exchange(true)) impl_->peer->close();
}

bool WebRtcSession::Receive(PacketHeader& header, std::vector<uint8_t>& payload, uint64_t* queue_wait_us) {
    auto& s = *impl_;
    std::unique_lock lock(s.mu);
    s.cv.wait(lock, [&] { return s.closed.load() || !s.packets.empty(); });
    if (s.closed.load()) return false;
    auto packet = std::move(s.packets.front());
    s.packets.pop_front();
    s.queued -= packet.bytes.size();
    lock.unlock();
    if (queue_wait_us) {
        const auto elapsed = std::chrono::steady_clock::now() - packet.enqueued_at;
        *queue_wait_us = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count());
    }
    auto& bytes = packet.bytes;
    std::memcpy(&header, bytes.data(), sizeof(header));
    if (header.magic != kProtocolMagic || header.version != kProtocolVersion ||
        header.payload_size != bytes.size() - sizeof(header)) return false;
    payload.resize(header.payload_size);
    if (!payload.empty()) std::memcpy(payload.data(), bytes.data() + sizeof(header), payload.size());
    return true;
}

bool WebRtcSession::Send(const PacketHeader& header, const void* payload) {
    auto& s = *impl_;
    if (header.type == static_cast<uint16_t>(PacketType::Ping)) {
        std::lock_guard lock(s.mu);
        s.health.Ping(std::chrono::steady_clock::now());
    }
    const auto size = sizeof(header) + header.payload_size;
    if (s.closed.load() || !s.control->isOpen() || size > kMessageLimit ||
        s.control->bufferedAmount() > kQueueLimit) return false;
    try {
        rtc::binary bytes(size);
        std::memcpy(bytes.data(), &header, sizeof(header));
        if (header.payload_size) std::memcpy(bytes.data() + sizeof(header), payload, header.payload_size);
        s.control->send(std::move(bytes));
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

bool WebRtcSession::SendVideo(const VideoFrameMeta& meta, const uint8_t* data, size_t size) {
    auto& s = *impl_;
    if (s.closed.load()) return false;
    if (!s.video->isOpen()) {
        s.keyframe.store(true);
        return true;
    }
    if (!s.video_open_seen) {
        s.video_open_seen = true;
        s.keyframe.store(true);
    }
    try {
        if (!s.first_capture) s.first_capture = meta.capture_qpc_us;
        const auto relative = meta.capture_qpc_us >= s.first_capture ? meta.capture_qpc_us - s.first_capture : 0;
        rtc::FrameInfo info{std::chrono::duration<double>(std::chrono::microseconds(relative))};
        info.isKeyFrame = (meta.flags & kVideoFlagKeyframe) != 0;
        s.video->sendFrame(reinterpret_cast<const rtc::byte*>(data), size, info);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

bool WebRtcSession::ConsumeKeyframeRequest() {
    const auto now = std::chrono::steady_clock::now();
    if (impl_->last_keyframe_request != std::chrono::steady_clock::time_point{} &&
        now - impl_->last_keyframe_request < 750ms) return false;
    if (!impl_->keyframe.exchange(false)) return false;
    impl_->last_keyframe_request = now;
    return true;
}

bool WebRtcSession::SupportsHighRateVideo() const { return impl_->high_rate_video; }

bool WebRtcSession::IsOnLink() const {
    // A direct ICE pair can still traverse the public Internet. Only use the
    // LAN startup budget when Windows knows a direct route to this peer.
    rtc::Candidate local, remote;
    if (!impl_->peer->getSelectedCandidatePair(&local, &remote)) return false;
    const auto address = remote.address();
    if (!address) return false;
    SOCKADDR_INET dest{};
    if (InetPtonA(AF_INET, address->c_str(), &dest.Ipv4.sin_addr) == 1) {
        dest.si_family = AF_INET;
    } else if (InetPtonA(AF_INET6, address->c_str(), &dest.Ipv6.sin6_addr) == 1) {
        dest.si_family = AF_INET6;
    } else return false;
    MIB_IPFORWARD_ROW2 route{};
    SOCKADDR_INET source{};
    if (GetBestRoute2(nullptr, 0, nullptr, &dest, 0, &route, &source) != NO_ERROR ||
        route.DestinationPrefix.PrefixLength == 0) return false;
    return dest.si_family == AF_INET ? route.NextHop.Ipv4.sin_addr.s_addr == INADDR_ANY
                                     : IN6_IS_ADDR_UNSPECIFIED(&route.NextHop.Ipv6.sin6_addr);
}

void WebRtcSession::SetImmediatePlayout(bool enabled) {
    auto& rtp = *impl_->rtp;
    if (!rtp.playoutDelayId) return;
    // WiredTransport serializes this update with SendVideo.
    const uint16_t minDelay = enabled ? 0 : 1;
    if (rtp.playoutDelayMin == minDelay) return;
    rtp.playoutDelayMin = minDelay;
    TXDR_LOG_INFO(enabled ? "WebRTC iPad supports immediate presentation (0-30 ms playout hint)."
                          : "WebRTC switched to a 10-30 ms playout hint.");
}

ActiveTransport WebRtcSession::Type() const {
    rtc::Candidate local, remote;
    if (!impl_->peer->getSelectedCandidatePair(&local, &remote)) return ActiveTransport::WebRtcUnknown;
    auto isRelay = [](rtc::Candidate selected, const std::optional<rtc::Description>& description) {
        if (selected.type() == rtc::Candidate::Type::Relayed) return true;
        if (!description || !selected.resolve()) return false;
        for (auto candidate : description->candidates()) {
            if (candidate.type() == rtc::Candidate::Type::Relayed && candidate.resolve() &&
                candidate.address() == selected.address() && candidate.port() == selected.port()) return true;
        }
        return false;
    };
    if (isRelay(local, impl_->peer->localDescription()) || isRelay(remote, impl_->peer->remoteDescription())) {
        return ActiveTransport::WebRtcRelay;
    }
    return local.transportType() == rtc::Candidate::TransportType::Udp &&
           remote.transportType() == rtc::Candidate::TransportType::Udp
        ? ActiveTransport::WebRtcDirect : ActiveTransport::WebRtcUnknown;
}

bool WebRtcHost::ValidConfig(const WebRtcConfig& config) {
    if (config.signaling_url.empty()) return true;
    if (!ParseEndpoint(config.signaling_url)) return false;
    try {
        PeerConfig(config);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

WebRtcHost::~WebRtcHost() { Stop(); }

std::shared_ptr<WebRtcSession> WebRtcHost::Poll(const WebRtcConfig& config, const std::string& key) {
    if (config != config_ || key != key_) {
        Stop();
        config_ = config;
        key_ = key;
        if (!config_.signaling_url.empty() && WirelessCrypto::IsPairingKey(key_) && ValidConfig(config_)) {
            worker_ = std::jthread([this, config, key](std::stop_token stop) { Listen(stop, config, key); });
        }
    }
    std::lock_guard lock(pending_mu_);
    return std::exchange(pending_, {});
}

void WebRtcHost::Stop() {
    if (worker_.joinable()) {
        worker_.request_stop();
        worker_.join();
    }
    {
        std::lock_guard lock(pending_mu_);
        pending_.reset();
    }
    config_ = {};
    key_.clear();
}

void WebRtcHost::Listen(std::stop_token stop, WebRtcConfig config, std::string key) {
    static std::once_flag logSetup;
    std::call_once(logSetup, [] {
        if (GetEnvironmentVariableW(L"TETHERXDR_WEBRTC_TRACE", nullptr, 0)) {
            rtc::InitLogger(rtc::LogLevel::Info, [](rtc::LogLevel, std::string detail) {
                TXDR_LOG_INFO("WebRTC: " + detail);
            });
        }
    });
    const auto endpoint = ParseEndpoint(config.signaling_url);
    const auto room = WirelessCrypto::PairingHmac(key, kRoomLabel);
    if (!endpoint || room.empty()) return;
    Rendezvous http(*endpoint, room);
    WebRtcPathFallback pathFallback;
    if (!config.bind_ipv4.empty()) TXDR_LOG_INFO("WebRTC media will bind to " + config.bind_ipv4 + ".");
    const auto& lastId = attempt_.last_id;
    const auto superseded = [&] {
        if (!attempt_.CheckDue(std::chrono::steady_clock::now())) return false;
        const auto current = http.Request(L"GET", L"/request");
        if (!attempt_.IsNew(current.status, current.body)) return false;
        TXDR_LOG_INFO("New WebRTC request superseded an unfinished handshake.");
        return true;
    };
    bool unavailable = false;
    while (!stop.stop_requested()) {
        const auto request = http.Request(L"GET", L"/request");
        if (!attempt_.IsNew(request.status, request.body)) {
            const bool error = request.status != 200 && request.status != 404;
            if (error && !unavailable) TXDR_LOG_WARN("WebRTC signaling is unavailable.");
            unavailable = error;
            if (!WaitStep(stop, 800ms)) break;
            continue;
        }
        unavailable = false;
        attempt_.Begin(request.body, std::chrono::steady_clock::now());
        const auto now = std::chrono::steady_clock::now();
        const bool forceRelay = pathFallback.ForceRelay(!config.turn_url.empty(), config.relay_only, now);
        const auto failedPath = [&] {
            if (!stop.stop_requested())
                pathFallback.FailedAttempt(!config.turn_url.empty(), config.relay_only, std::chrono::steady_clock::now());
        };
        const std::wstring prefix = L"/" + std::wstring(lastId.begin(), lastId.end());
        try {
            auto selected = config;
            selected.relay_only = forceRelay;
            if (forceRelay && !config.relay_only)
                TXDR_LOG_INFO("WebRTC retry via TURN after an interrupted direct path.");
            auto impl = std::make_shared<WebRtcSession::Impl>(PeerConfig(selected));
            auto session = std::shared_ptr<WebRtcSession>(new WebRtcSession(impl));
            impl->Start();
            bool replaced = false;
            auto deadline = std::chrono::steady_clock::now() + 15s;
            while (impl->peer->gatheringState() != rtc::PeerConnection::GatheringState::Complete &&
                   std::chrono::steady_clock::now() < deadline && WaitStep(stop, 50ms)) {
                if (superseded()) { replaced = true; break; }
            }
            if (replaced) continue;
            if (stop.stop_requested()) return;
            const auto description = impl->peer->localDescription();
            const auto sdp = description ? std::string(*description) : std::string{};
            if (sdp.find("a=candidate:") == std::string::npos ||
                (forceRelay && sdp.find(" typ relay") == std::string::npos)) {
                failedPath();
                TXDR_LOG_WARN(forceRelay ? "WebRTC did not obtain a TURN candidate." : "WebRTC did not obtain an ICE candidate.");
                continue;
            }
            const auto offer = SignOffer(key, lastId, sdp);
            if (offer.empty()) continue;
            bool sent = false;
            for (int retry = 0; retry < 3 && !stop.stop_requested(); ++retry) {
                const auto status = http.Request(L"PUT", prefix + L"/offer", offer).status;
                if (status == 204) { sent = true; break; }
                if ((status && status < 500) || !WaitStep(stop, 350ms) || superseded()) break;
            }
            if (!sent) { TXDR_LOG_WARN("WebRTC could not publish the offer."); continue; }
            deadline = std::chrono::steady_clock::now() + 40s;
            std::optional<std::string> answer;
            while (std::chrono::steady_clock::now() < deadline && WaitStep(stop, 350ms)) {
                auto reply = http.Request(L"GET", prefix + L"/answer");
                if (reply.status == 200) {
                    answer = VerifyAnswer(key, lastId, reply.body);
                    if (!answer) TXDR_LOG_WARN("WebRTC answer authentication failed.");
                    break;
                }
                if (superseded()) break;
            }
            if (!answer || stop.stop_requested()) continue;
            rtc::Description remote(*answer, rtc::Description::Type::Answer);
            impl->high_rate_video = SupportsH264Level52(remote);
            const bool supportsPlayoutDelay = SupportsPlayoutDelay(remote);
            TXDR_LOG_INFO(impl->high_rate_video ? "WebRTC H.264 Level 5.2 negotiated."
                                               : "WebRTC peer uses the legacy H.264 profile.");
            impl->peer->setRemoteDescription(std::move(remote));
            deadline = std::chrono::steady_clock::now() + 18s;
            while (!impl->control->isOpen() && !impl->closed.load() &&
                   std::chrono::steady_clock::now() < deadline && WaitStep(stop, 50ms)) {
                if (superseded()) { replaced = true; break; }
            }
            if (replaced) { failedPath(); continue; }
            if (!impl->control->isOpen() || impl->closed.load() || stop.stop_requested()) {
                failedPath();
                TXDR_LOG_WARN("WebRTC did not establish a control channel.");
                continue;
            }
            const auto path = session->Type();
            if (forceRelay && path != ActiveTransport::WebRtcRelay) {
                failedPath();
                TXDR_LOG_WARN("WebRTC TURN-only test refused an ICE path without a relay candidate.");
                continue;
            }
            if (supportsPlayoutDelay && path == ActiveTransport::WebRtcDirect) {
                // A zero minimum can produce zero render timestamps on iPad,
                // which RTCMTLVideoView treats as already drawn. Units are 10 ms.
                impl->rtp->playoutDelayMin = 1;
                impl->rtp->playoutDelayMax = 3;
                impl->rtp->playoutDelayId = kPlayoutDelayExtId;
                TXDR_LOG_INFO("WebRTC direct video negotiated a 10-30 ms playout delay hint.");
            }
            {
                std::lock_guard lock(pending_mu_);
                pending_ = session;
            }
            // A half-open SCTP channel used to occupy the listener indefinitely.
            // Never interrupt a responsive session or infer a disconnect from
            // silence alone. A new attempt still completes normal authentication.
            while (!impl->closed.load() && WaitStep(stop, 100ms)) {
                if (!impl->Stalled() || !attempt_.CheckDue(std::chrono::steady_clock::now())) continue;
                const auto newer = http.Request(L"GET", L"/request");
                const bool newRequest = attempt_.IsNew(newer.status, newer.body);
                if (newRequest)
                    impl->SignalClosed("new request after control channel stalled", true);
            }
            // A remote close may race a stall. Prefer relay only for a prompt
            // reconnect after a direct transport loss, never evict a live peer.
            if (path == ActiveTransport::WebRtcDirect && impl->transportLost.load()) failedPath();
            session->Close();
            {
                std::lock_guard lock(pending_mu_);
                if (pending_ == session) pending_.reset();
            }
        } catch (const std::exception&) {
            TXDR_LOG_WARN("WebRTC negotiation failed.");
        }
    }
}

} // namespace tetherxdr

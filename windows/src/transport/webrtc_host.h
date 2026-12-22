#pragma once

#include "core/config.h"
#include "transport/webrtc_attempt.h"

#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace tetherxdr {

class WebRtcSession {
public:
    ~WebRtcSession();
    bool Receive(PacketHeader& header, std::vector<uint8_t>& payload, uint64_t* queue_wait_us = nullptr);
    bool Send(const PacketHeader& header, const void* payload);
    bool SendVideo(const VideoFrameMeta& meta, const uint8_t* data, size_t size);
    bool ConsumeKeyframeRequest();
    bool SupportsHighRateVideo() const;
    bool IsOnLink() const;
    void SetImmediatePlayout(bool enabled);
    ActiveTransport Type() const;
    void Close();

private:
    friend class WebRtcHost;
    struct Impl;
    explicit WebRtcSession(std::shared_ptr<Impl> session);
    std::shared_ptr<Impl> impl_;
};

class WebRtcHost {
public:
    ~WebRtcHost();
    static bool ValidConfig(const WebRtcConfig& config);
    std::shared_ptr<WebRtcSession> Poll(const WebRtcConfig& config, const std::string& key);
    void Stop();

private:
    void Listen(std::stop_token stop, WebRtcConfig config, std::string key);

    WebRtcConfig config_;
    std::string key_;
    WebRtcAttempt attempt_; // Only touched by the joined listener thread.
    std::jthread worker_;
    std::mutex pending_mu_;
    std::shared_ptr<WebRtcSession> pending_;
};

} // namespace tetherxdr

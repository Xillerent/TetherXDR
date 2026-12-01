#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <thread>
#include "tetherxdr_protocol.h"

namespace tetherxdr {

class WasapiLoopbackCapture {
public:
    using AudioCallback = std::function<void(const AudioPacketMeta&, const uint8_t*, uint32_t)>;

    WasapiLoopbackCapture() = default;
    ~WasapiLoopbackCapture();

    bool Start(AudioCallback cb);
    void Stop();
    bool IsRunning() const { return running_.load(); }

private:
    void CaptureThread();

    std::atomic<bool> running_{false};
    std::thread thread_;
    AudioCallback callback_;
};

} // namespace tetherxdr

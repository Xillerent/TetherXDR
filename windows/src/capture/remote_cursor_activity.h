#pragma once

#include <atomic>
#include <cstdint>

namespace tetherxdr {

// Tracks short-lived remote mouse activity without blocking the transport
// callback. The capture thread consumes this state and applies cursor settings.
class RemoteCursorActivity {
public:
    static constexpr uint64_t kIdleTimeoutUs = 1'000'000;

    void Notify(uint64_t nowUs) noexcept {
        expiry_us_.store(nowUs + kIdleTimeoutUs, std::memory_order_release);
    }

    void Clear() noexcept {
        expiry_us_.store(0, std::memory_order_release);
    }

    bool IsActive(uint64_t nowUs) const noexcept {
        const uint64_t expiry = expiry_us_.load(std::memory_order_acquire);
        return expiry != 0 && nowUs < expiry;
    }

private:
    std::atomic<uint64_t> expiry_us_{0};
};

} // namespace tetherxdr

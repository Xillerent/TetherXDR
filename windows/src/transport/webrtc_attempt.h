#pragma once

#include <chrono>
#include <string>
#include <string_view>

namespace tetherxdr {

// Nonces identify individual offers. A stopped listener can restart while
// the rendezvous server still has the old answer cached for five minutes.
struct WebRtcAttempt {
    std::string last_id;
    bool IsNew(unsigned status, std::string_view id) const {
        return status == 200 && id.size() == 32 &&
               id.find_first_not_of("0123456789abcdef") == std::string_view::npos &&
               id != last_id;
    }

    using Clock = std::chrono::steady_clock;
    Clock::time_point next_check{};
    bool CheckDue(Clock::time_point now) {
        if (now < next_check) return false;
        next_check = now + std::chrono::seconds(1);
        return true;
    }
    void Begin(const std::string& id, Clock::time_point now) {
        last_id = id;
        next_check = now + std::chrono::seconds(1);
    }
};

} // namespace tetherxdr

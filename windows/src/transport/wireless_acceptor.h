#pragma once

#include <winsock2.h>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "transport/wireless_crypto.h"

namespace tetherxdr {

class WirelessAcceptor {
public:
    ~WirelessAcceptor();
    SOCKET Poll(const std::string& key, const std::string& relay, std::unique_ptr<WirelessCrypto>& crypto,
                bool& viaRelay);
    void Stop();

private:
    void Listen(std::stop_token stop);

    std::string key_;
    std::string relay_;
    std::jthread worker_;
    std::mutex result_mu_;
    SOCKET ready_ = INVALID_SOCKET;
    std::unique_ptr<WirelessCrypto> ready_crypto_;
    ULONGLONG ready_at_ = 0;
    bool ready_relay_ = false;
};

bool IsWirelessRelayAddress(const std::string& value);
bool IsTailscaleConnection(SOCKET socket);
std::vector<std::string> WirelessHostAddresses();

} // namespace tetherxdr

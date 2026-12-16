#pragma once
#include <stop_token>

#include <winsock2.h>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace tetherxdr {

// Authenticated record layer for the wireless TCP transport. Accept performs
// the host side of the TXW1 handshake; call only after socket timeouts are set.
class WirelessCrypto {
public:
    ~WirelessCrypto();
    static std::string GeneratePairingKey();
    static bool IsPairingKey(const std::string& key);
    static std::string RelayRoom(const std::string& hexKey);
    static std::string PairingHmac(const std::string& hexKey, std::string_view input);
    static bool VerifyPairingHmac(const std::string& hexKey, std::string_view input, std::string_view tag);

    bool Accept(SOCKET socket, const std::string& hexKey, std::stop_token stop = {});
    bool Send(SOCKET socket, const std::vector<uint8_t>& plaintext);
    bool Receive(SOCKET socket, std::vector<uint8_t>& out);

private:
    std::vector<uint8_t> key_host_to_ipad_;
    std::vector<uint8_t> key_ipad_to_host_;
    uint64_t send_sequence_ = 0;
    uint64_t receive_sequence_ = 0;
    bool accepted_ = false;
    std::mutex send_mutex_;
    std::mutex receive_mutex_;
};

} // namespace tetherxdr

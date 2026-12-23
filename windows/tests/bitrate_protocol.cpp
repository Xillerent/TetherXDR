#include "tetherxdr_protocol.h"
#include <cstring>

using namespace tetherxdr;

int main() {
    static_assert(static_cast<uint16_t>(PacketType::WiredBitrate) == 0x005A);
    static_assert(kHelloAckHeaderFlagWiredBitrate == 0x80000000u);
    static_assert(IsValidWiredBitrate({0}) && IsValidWiredBitrate({1}));
    static_assert(IsValidWiredBitrate({5000}) && !IsValidWiredBitrate({5001}));
    static_assert(!IsValidWiredBitrate({65535}));
    static_assert(IsValidWirelessProfile({1920, 1080, 60, 200}));
    static_assert(!IsValidWirelessProfile({1920, 1080, 60, 201}));
    static_assert(!IsValidWirelessProfile({1920, 1080, 60, 2}));
    const unsigned char ipadBytes[] = {0x88, 0x13};
    WiredBitratePayload request{};
    std::memcpy(&request, ipadBytes, sizeof(request));
    return request.mbps == 5000 ? 0 : 1;
}

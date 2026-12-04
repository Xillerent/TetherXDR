#pragma once

#include <cstdint>

namespace tetherxdr {

struct UsbLinkEvidence {
    bool uniqueTarget = false;
    uint8_t rateState = 0; // 0=unknown, 1=exact USB tier, 2=lower bound
    uint32_t rateMbps = 0;
};

// Read-only, conservative probe. It only reports a PnP link speed when exactly one
// supported iOS USB composite device can be matched to a connected hub port.
UsbLinkEvidence QuerySingleIosUsbLinkEvidence();

// Reports the local interface driver's TransmitLinkSpeed for the active TCP path.
// This is NIC-reported link speed, not cable capability or application goodput.
bool QueryNicLinkRate(uint32_t interfaceIndex, uint32_t& rateMbps);

} // namespace tetherxdr

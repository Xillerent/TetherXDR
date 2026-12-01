#pragma once

#include <winsock2.h>
#include <cstdint>
#include <string>
#include <vector>

namespace tetherxdr {

struct UsbIosDevice {
    int32_t device_id = 0;
    std::string serial;
    std::string connection_type; // "USB"
};

class UsbMuxClient {
public:
    static bool IsServiceAvailable();
    static std::vector<UsbIosDevice> ListUsbDevices();

    // Connects to target iPad local TCP port (e.g. 27420) via Windows Apple Mobile Device usbmuxd (127.0.0.1:27015)
    static SOCKET ConnectToDevicePort(int32_t deviceId, uint16_t devicePort);

private:
    static SOCKET ConnectControlSocket();
    static bool SendPlistMessage(SOCKET sock, uint32_t tag, const std::string& xmlPlist);
    static bool RecvPlistMessage(SOCKET sock, std::string& outXml);
};

} // namespace tetherxdr

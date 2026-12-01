#include "transport/usbmux_client.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <chrono>
#include <climits>
#include <cstdint>
#include <iostream>
#include <regex>
#include <string>
#include <vector>

namespace {

class SocketGuard {
public:
    explicit SocketGuard(SOCKET value) : value_(value) {}
    ~SocketGuard() {
        if (value_ != INVALID_SOCKET) {
            shutdown(value_, SD_BOTH);
            closesocket(value_);
        }
    }
    SOCKET get() const { return value_; }
private:
    SOCKET value_;
};

bool WaitReadable(SOCKET socket, std::chrono::steady_clock::time_point deadline) {
    const auto now = std::chrono::steady_clock::now();
    if (now >= deadline) return false;
    const auto remaining = std::chrono::duration_cast<std::chrono::microseconds>(deadline - now);
    timeval timeout{};
    timeout.tv_sec = static_cast<long>(remaining.count() / 1000000);
    timeout.tv_usec = static_cast<long>(remaining.count() % 1000000);
    fd_set readSet;
    FD_ZERO(&readSet);
    FD_SET(socket, &readSet);
    return select(0, &readSet, nullptr, nullptr, &timeout) > 0;
}

bool SendAll(SOCKET socket, const char* bytes, size_t length) {
    size_t sent = 0;
    while (sent < length) {
        const int chunk = static_cast<int>((std::min)(length - sent, static_cast<size_t>(INT_MAX)));
        const int result = send(socket, bytes + sent, chunk, 0);
        if (result <= 0) return false;
        sent += static_cast<size_t>(result);
    }
    return true;
}

bool ReceiveExact(SOCKET socket, char* bytes, size_t length) {
    size_t received = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (received < length) {
        if (!WaitReadable(socket, deadline)) return false;
        const int chunk = static_cast<int>((std::min)(length - received, static_cast<size_t>(INT_MAX)));
        const int result = recv(socket, bytes + received, chunk, 0);
        if (result <= 0) return false;
        received += static_cast<size_t>(result);
    }
    return true;
}

bool QueryLockdownValue(SOCKET socket, const std::string& key, std::string& value) {
    const std::string request =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
        "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">"
        "<plist version=\"1.0\"><dict>"
        "<key>Label</key><string>TetherXDR read-only USB diagnostic</string>"
        "<key>Request</key><string>GetValue</string>"
        "<key>Key</key><string>" + key + "</string>"
        "</dict></plist>";

    const uint32_t networkLength = htonl(static_cast<uint32_t>(request.size()));
    if (!SendAll(socket, reinterpret_cast<const char*>(&networkLength), sizeof(networkLength)) ||
        !SendAll(socket, request.data(), request.size())) return false;

    uint32_t responseLength = 0;
    if (!ReceiveExact(socket, reinterpret_cast<char*>(&responseLength), sizeof(responseLength))) return false;
    const uint32_t length = ntohl(responseLength);
    if (length == 0 || length > 64 * 1024) return false;

    std::string response(length, '\0');
    if (!ReceiveExact(socket, response.data(), response.size())) return false;
    const std::regex valueRegex(R"(<key>Value</key>\s*<string>([^<]*)</string>)");
    std::smatch match;
    if (!std::regex_search(response, match, valueRegex)) return false;
    value = match[1].str();
    return true;
}

int RunReadOnlyDiagnostic() {
    const auto devices = tetherxdr::UsbMuxClient::ListUsbDevices();
    std::vector<const tetherxdr::UsbIosDevice*> usbDevices;
    for (const auto& device : devices) {
        if (device.connection_type == "USB") usbDevices.push_back(&device);
    }
    if (usbDevices.size() != 1) {
        std::cerr << "Expected exactly one USB device; UsbMuxClient returned " << devices.size()
                  << " entries, of which " << usbDevices.size() << " report ConnectionType=USB.\n";
        return 2;
    }

    SocketGuard lockdown(tetherxdr::UsbMuxClient::ConnectToDevicePort(usbDevices.front()->device_id, 62078));
    if (lockdown.get() == INVALID_SOCKET) {
        std::cerr << "Could not open the device lockdownd service on port 62078.\n";
        return 3;
    }

    DWORD receiveTimeout = 0;
    DWORD sendTimeout = 0;
    int timeoutSize = sizeof(DWORD);
    if (getsockopt(lockdown.get(), SOL_SOCKET, SO_RCVTIMEO,
                   reinterpret_cast<char*>(&receiveTimeout), &timeoutSize) != 0 || receiveTimeout != 0) {
        std::cerr << "Stream socket receive timeout was not disabled.\n";
        return 4;
    }
    timeoutSize = sizeof(DWORD);
    if (getsockopt(lockdown.get(), SOL_SOCKET, SO_SNDTIMEO,
                   reinterpret_cast<char*>(&sendTimeout), &timeoutSize) != 0 || sendTimeout != 1000) {
        std::cerr << "Stream socket send timeout is not the expected bounded 1000 ms.\n";
        return 5;
    }

    std::string deviceClass;
    std::string productType;
    if (!QueryLockdownValue(lockdown.get(), "DeviceClass", deviceClass) ||
        !QueryLockdownValue(lockdown.get(), "ProductType", productType)) {
        std::cerr << "Read-only lockdownd DeviceClass/ProductType query failed.\n";
        return 6;
    }

    std::cout << "DeviceClass: " << deviceClass << "\n"
              << "ProductType: " << productType << "\n"
              << "Stream socket timeouts: receive=disabled (shutdown-interruptible), send="
              << sendTimeout << " ms\n";
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 1) {
        std::cout << "No device access performed. To opt in, run: usb_device_smoke --read-only-lockdown-query\n";
        return 0;
    }
    if (argc != 2 || std::string(argv[1]) != "--read-only-lockdown-query") {
        std::cerr << "Usage: usb_device_smoke [--read-only-lockdown-query]\n";
        return 64;
    }
    return RunReadOnlyDiagnostic();
}

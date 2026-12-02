#include <windows.h>
#include <winioctl.h>
#include <initguid.h>
#include <cfgmgr32.h>
#include <devpkey.h>
#include <usb.h>
#include <usbiodef.h>
#include <usbioctl.h>
#include <usbspec.h>

#include <algorithm>
#include <cstdint>
#include <cwctype>
#include <iomanip>
#include <iostream>
#include <optional>
#include <regex>
#include <string>
#include <vector>

namespace {

struct Handle {
    HANDLE value = INVALID_HANDLE_VALUE;
    ~Handle() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};

struct SpeedResult {
    std::wstring speedClass;
    std::wstring nominalRate;
    std::wstring evidence;
    bool v2Available = false;
    bool ssCapable = false;
    bool sspCapable = false;
    bool operatingSS = false;
    bool operatingSSP = false;
};

std::wstring ErrorLine(const wchar_t* operation, DWORD code) {
    return std::wstring(operation) + L" failed (code " + std::to_wstring(code) + L")";
}

bool GetDevNodeString(DEVINST devInst, const DEVPROPKEY& key,
                      DEVPROPTYPE expectedType, std::wstring& value) {
    DEVPROPTYPE type = 0;
    ULONG bytes = 0;
    CONFIGRET cr = CM_Get_DevNode_PropertyW(devInst, &key, &type, nullptr, &bytes, 0);
    if (cr != CR_BUFFER_SMALL || type != expectedType || bytes < sizeof(wchar_t)) return false;
    std::vector<BYTE> data(bytes, 0);
    cr = CM_Get_DevNode_PropertyW(devInst, &key, &type, data.data(), &bytes, 0);
    if (cr != CR_SUCCESS || type != expectedType) return false;
    value.assign(reinterpret_cast<const wchar_t*>(data.data()));
    return true;
}

std::optional<std::wstring> GetDeviceInterfaceInstanceId(const std::wstring& path) {
    DEVPROPTYPE type = 0;
    ULONG bytes = 0;
    CONFIGRET cr = CM_Get_Device_Interface_PropertyW(path.c_str(), &DEVPKEY_Device_InstanceId,
                                                     &type, nullptr, &bytes, 0);
    if (cr != CR_BUFFER_SMALL || type != DEVPROP_TYPE_STRING || bytes < sizeof(wchar_t)) return std::nullopt;
    std::vector<BYTE> data(bytes, 0);
    cr = CM_Get_Device_Interface_PropertyW(path.c_str(), &DEVPKEY_Device_InstanceId,
                                          &type, data.data(), &bytes, 0);
    if (cr != CR_SUCCESS || type != DEVPROP_TYPE_STRING) return std::nullopt;
    return std::wstring(reinterpret_cast<const wchar_t*>(data.data()));
}

std::optional<std::wstring> FindHubInterface(const std::wstring& hubInstanceId) {
    ULONG chars = 0;
    CONFIGRET cr = CM_Get_Device_Interface_List_SizeW(
        &chars, const_cast<GUID*>(&GUID_DEVINTERFACE_USB_HUB), nullptr,
        CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
    if (cr != CR_SUCCESS || chars == 0) return std::nullopt;

    std::vector<wchar_t> paths(chars, L'\0');
    cr = CM_Get_Device_Interface_ListW(
        const_cast<GUID*>(&GUID_DEVINTERFACE_USB_HUB), nullptr, paths.data(), chars,
        CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
    if (cr != CR_SUCCESS) return std::nullopt;

    for (const wchar_t* current = paths.data(); *current; current += wcslen(current) + 1) {
        const std::wstring path(current);
        const auto instanceId = GetDeviceInterfaceInstanceId(path);
        if (instanceId && _wcsicmp(instanceId->c_str(), hubInstanceId.c_str()) == 0) return path;
    }
    return std::nullopt;
}

bool ParseHexComponent(const std::wstring& instanceId, const wchar_t* prefix, USHORT& value) {
    std::wstring upper = instanceId;
    std::transform(upper.begin(), upper.end(), upper.begin(), towupper);
    const auto at = upper.find(prefix);
    if (at == std::wstring::npos || at + 8 > upper.size()) return false;
    try {
        value = static_cast<USHORT>(std::stoul(upper.substr(at + 4, 4), nullptr, 16));
        return true;
    } catch (...) {
        return false;
    }
}

std::optional<ULONG> ParsePort(const std::wstring& locationInfo) {
    static const std::wregex pattern(LR"(Port_#([0-9]+))", std::regex_constants::icase);
    std::wsmatch match;
    if (!std::regex_search(locationInfo, match, pattern)) return std::nullopt;
    try { return static_cast<ULONG>(std::stoul(match[1].str())); }
    catch (...) { return std::nullopt; }
}

bool QueryConnection(HANDLE hub, ULONG port, std::vector<BYTE>& buffer) {
    constexpr size_t kPipeListCapacity = 256;
    buffer.assign(sizeof(USB_NODE_CONNECTION_INFORMATION_EX) +
                      kPipeListCapacity * sizeof(USB_PIPE_INFO), 0);
    auto* info = reinterpret_cast<USB_NODE_CONNECTION_INFORMATION_EX*>(buffer.data());
    info->ConnectionIndex = port;
    DWORD returned = 0;
    return DeviceIoControl(hub, IOCTL_USB_GET_NODE_CONNECTION_INFORMATION_EX,
                           info, static_cast<DWORD>(buffer.size()), info,
                           static_cast<DWORD>(buffer.size()), &returned, nullptr) != FALSE &&
           returned >= offsetof(USB_NODE_CONNECTION_INFORMATION_EX, PipeList);
}

bool QueryConnectionV2(HANDLE hub, ULONG port, USB_NODE_CONNECTION_INFORMATION_EX_V2& info) {
    ZeroMemory(&info, sizeof(info));
    info.ConnectionIndex = port;
    info.Length = sizeof(info);
    info.SupportedUsbProtocols.ul = 0x7; // USB 1.1, 2.0 and 3.0 protocol definitions.
    DWORD returned = 0;
    return DeviceIoControl(hub, IOCTL_USB_GET_NODE_CONNECTION_INFORMATION_EX_V2,
                           &info, sizeof(info), &info, sizeof(info), &returned, nullptr) != FALSE &&
           returned >= sizeof(info);
}

SpeedResult ClassifySpeed(const USB_NODE_CONNECTION_INFORMATION_EX& v1,
                          const USB_NODE_CONNECTION_INFORMATION_EX_V2* v2) {
    SpeedResult result;
    result.v2Available = v2 != nullptr;
    if (v2) {
        result.ssCapable = v2->Flags.DeviceIsSuperSpeedCapableOrHigher != 0;
        result.sspCapable = v2->Flags.DeviceIsSuperSpeedPlusCapableOrHigher != 0;
        result.operatingSS = v2->Flags.DeviceIsOperatingAtSuperSpeedOrHigher != 0;
        result.operatingSSP = v2->Flags.DeviceIsOperatingAtSuperSpeedPlusOrHigher != 0;
    }

    if (result.operatingSSP) {
        result.speedClass = L"SuperSpeedPlus-or-higher";
        result.nominalRate = L"10 or 20 Gb/s signaling class; Windows flag does not distinguish rate";
        result.evidence = L"EX_V2 reports operating SuperSpeedPlus-or-higher";
    } else if (result.operatingSS) {
        result.speedClass = L"SuperSpeed";
        result.nominalRate = L"5 Gb/s nominal signaling rate";
        result.evidence = L"EX_V2 reports operating SuperSpeed-or-higher, not Plus";
    } else {
        switch (v1.Speed) {
        case UsbSuperSpeed:
            result.speedClass = L"SuperSpeed (EX fallback)";
            result.nominalRate = L"5 Gb/s nominal signaling rate";
            result.evidence = L"EX reports UsbSuperSpeed; EX_V2 did not report operation at SuperSpeed";
            break;
        case UsbHighSpeed:
            result.speedClass = L"High-Speed";
            result.nominalRate = L"480 Mb/s nominal signaling rate";
            result.evidence = L"EX reports UsbHighSpeed";
            break;
        case UsbFullSpeed:
            result.speedClass = L"Full-Speed";
            result.nominalRate = L"12 Mb/s nominal signaling rate";
            result.evidence = L"EX reports UsbFullSpeed";
            break;
        case UsbLowSpeed:
            result.speedClass = L"Low-Speed";
            result.nominalRate = L"1.5 Mb/s nominal signaling rate";
            result.evidence = L"EX reports UsbLowSpeed";
            break;
        default:
            result.speedClass = L"Unknown";
            result.nominalRate = L"Unknown";
            result.evidence = L"EX speed value is not recognized";
            break;
        }
    }
    return result;
}

void PrintJson(USHORT vendor, USHORT product, ULONG port, const SpeedResult& speed) {
    std::wcout << L"{\n"
               << L"  \"target\": \"Apple Mobile Device USB Composite Device\",\n"
               << L"  \"descriptor_vendor_id\": \"" << std::hex << std::uppercase << std::setw(4)
               << std::setfill(L'0') << vendor << L"\",\n"
               << L"  \"descriptor_product_id\": \"" << std::setw(4) << product << L"\",\n"
               << std::dec << L"  \"hub_port\": " << port << L",\n"
               << L"  \"speed_class\": \"" << speed.speedClass << L"\",\n"
               << L"  \"nominal_signaling_rate\": \"" << speed.nominalRate << L"\",\n"
               << L"  \"evidence\": \"" << speed.evidence << L"\",\n"
               << L"  \"ex_v2_available\": " << (speed.v2Available ? L"true" : L"false") << L",\n"
               << L"  \"operating_superspeed_or_higher\": " << (speed.operatingSS ? L"true" : L"false") << L",\n"
               << L"  \"operating_superspeedplus_or_higher\": " << (speed.operatingSSP ? L"true" : L"false") << L",\n"
               << L"  \"superspeed_capable_flag\": " << (speed.ssCapable ? L"true" : L"false") << L",\n"
               << L"  \"superspeedplus_capable_flag\": " << (speed.sspCapable ? L"true" : L"false") << L",\n"
               << L"  \"application_payload_rate_measured\": false,\n"
               << L"  \"serial_or_instance_path_logged\": false\n"
               << L"}\n";
}

int Run(const std::wstring& instanceId) {
    DEVINST target = 0;
    CONFIGRET cr = CM_Locate_DevNodeW(&target, const_cast<LPWSTR>(instanceId.c_str()), CM_LOCATE_DEVNODE_NORMAL);
    if (cr != CR_SUCCESS) {
        std::wcerr << L"Target device instance could not be located (CM code " << cr << L").\n";
        return 2;
    }

    USHORT expectedVendor = 0, expectedProduct = 0;
    if (!ParseHexComponent(instanceId, L"VID_", expectedVendor) ||
        !ParseHexComponent(instanceId, L"PID_", expectedProduct)) {
        std::wcerr << L"Target instance path does not include a verifiable USB VID/PID.\n";
        return 2;
    }

    std::wstring friendlyName, locationInfo;
    if (!GetDevNodeString(target, DEVPKEY_Device_FriendlyName, DEVPROP_TYPE_STRING, friendlyName) ||
        friendlyName != L"Apple Mobile Device USB Composite Device" ||
        !GetDevNodeString(target, DEVPKEY_Device_LocationInfo, DEVPROP_TYPE_STRING, locationInfo)) {
        std::wcerr << L"Target name or physical port location could not be verified.\n";
        return 2;
    }
    const auto expectedPort = ParsePort(locationInfo);
    if (!expectedPort) {
        std::wcerr << L"Target device location does not expose a hub port number.\n";
        return 2;
    }

    DEVINST parent = 0;
    cr = CM_Get_Parent(&parent, target, 0);
    if (cr != CR_SUCCESS) {
        std::wcerr << L"Could not resolve the target's parent hub (CM code " << cr << L").\n";
        return 3;
    }
    wchar_t parentId[MAX_DEVICE_ID_LEN]{};
    cr = CM_Get_Device_IDW(parent, parentId, ARRAYSIZE(parentId), 0);
    if (cr != CR_SUCCESS) {
        std::wcerr << L"Could not read the parent hub device ID (CM code " << cr << L").\n";
        return 3;
    }
    const auto hubPath = FindHubInterface(parentId);
    if (!hubPath) {
        std::wcerr << L"No present USB hub interface matched the target's parent hub.\n";
        return 3;
    }

    Handle hub{CreateFileW(hubPath->c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
    if (hub.value == INVALID_HANDLE_VALUE) {
        std::wcerr << ErrorLine(L"Opening the matched USB hub interface read-only", GetLastError()) << L".\n";
        return 4;
    }

    std::vector<BYTE> connectionBuffer;
    if (!QueryConnection(hub.value, *expectedPort, connectionBuffer)) {
        std::wcerr << ErrorLine(L"Querying the target USB hub port descriptor", GetLastError()) << L".\n";
        return 5;
    }
    const auto& connection = *reinterpret_cast<const USB_NODE_CONNECTION_INFORMATION_EX*>(connectionBuffer.data());
    if (connection.ConnectionStatus != DeviceConnected ||
        connection.DeviceDescriptor.idVendor != expectedVendor ||
        connection.DeviceDescriptor.idProduct != expectedProduct) {
        std::wcerr << L"Hub port connection status or descriptor VID/PID did not match the target device.\n";
        return 6;
    }

    USB_NODE_CONNECTION_INFORMATION_EX_V2 v2{};
    const bool hasV2 = QueryConnectionV2(hub.value, *expectedPort, v2);
    const auto speed = ClassifySpeed(connection, hasV2 ? &v2 : nullptr);
    PrintJson(connection.DeviceDescriptor.idVendor, connection.DeviceDescriptor.idProduct,
              *expectedPort, speed);
    return 0;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc != 2 || std::wstring(argv[1]) == L"--help") {
        std::wcerr << L"Usage: tetherxdr_usb_link_speed.exe <USB device instance path>\n"
                   << L"Reads only PnP properties and the parent USB hub connection descriptor.\n"
                   << L"PowerShell: $d=@(Get-PnpDevice -PresentOnly | Where-Object FriendlyName -eq 'Apple Mobile Device USB Composite Device'); if ($d.Count -ne 1) { throw 'Expected one device' }; & .\\tetherxdr_usb_link_speed.exe $d[0].InstanceId\n"
                   << L"Do not echo, store, or publish the instance path.\n";
        return argc == 2 ? 0 : 64;
    }
    return Run(argv[1]);
}

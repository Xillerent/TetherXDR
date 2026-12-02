#include "usb_link_diagnostic.h"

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
#include <cwchar>
#include <optional>
#include <string>
#include <vector>

namespace tetherxdr {
namespace {

bool GetStringProperty(DEVINST dev, const DEVPROPKEY& key, std::wstring& out) {
    DEVPROPTYPE type = 0;
    ULONG bytes = 0;
    auto cr = CM_Get_DevNode_PropertyW(dev, &key, &type, nullptr, &bytes, 0);
    if (cr != CR_BUFFER_SMALL || type != DEVPROP_TYPE_STRING || bytes < sizeof(wchar_t)) return false;
    std::vector<BYTE> buffer(bytes, 0);
    cr = CM_Get_DevNode_PropertyW(dev, &key, &type, buffer.data(), &bytes, 0);
    if (cr != CR_SUCCESS || type != DEVPROP_TYPE_STRING) return false;
    out.assign(reinterpret_cast<const wchar_t*>(buffer.data()));
    return true;
}

bool GetInterfaceInstanceId(const std::wstring& path, std::wstring& id) {
    DEVPROPTYPE type = 0;
    ULONG bytes = 0;
    auto cr = CM_Get_Device_Interface_PropertyW(path.c_str(), &DEVPKEY_Device_InstanceId,
                                                 &type, nullptr, &bytes, 0);
    if (cr != CR_BUFFER_SMALL || type != DEVPROP_TYPE_STRING || bytes < sizeof(wchar_t)) return false;
    std::vector<BYTE> buffer(bytes, 0);
    cr = CM_Get_Device_Interface_PropertyW(path.c_str(), &DEVPKEY_Device_InstanceId,
                                            &type, buffer.data(), &bytes, 0);
    if (cr != CR_SUCCESS || type != DEVPROP_TYPE_STRING) return false;
    id.assign(reinterpret_cast<const wchar_t*>(buffer.data()));
    return true;
}

std::optional<std::wstring> FindHub(const std::wstring& instanceId) {
    ULONG chars = 0;
    auto cr = CM_Get_Device_Interface_List_SizeW(&chars,
        const_cast<GUID*>(&GUID_DEVINTERFACE_USB_HUB), nullptr, CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
    if (cr != CR_SUCCESS || chars == 0) return std::nullopt;
    std::vector<wchar_t> paths(chars, L'\0');
    cr = CM_Get_Device_Interface_ListW(const_cast<GUID*>(&GUID_DEVINTERFACE_USB_HUB), nullptr,
        paths.data(), chars, CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
    if (cr != CR_SUCCESS) return std::nullopt;
    for (const wchar_t* p = paths.data(); *p; p += wcslen(p) + 1) {
        std::wstring candidate;
        if (GetInterfaceInstanceId(p, candidate) && _wcsicmp(candidate.c_str(), instanceId.c_str()) == 0)
            return std::wstring(p);
    }
    return std::nullopt;
}

bool ParsePort(const std::wstring& text, ULONG& port) {
    const auto at = text.find(L"Port_#");
    if (at == std::wstring::npos) return false;
    const auto first = text.c_str() + at + 6;
    wchar_t* end = nullptr;
    const auto value = wcstoul(first, &end, 10);
    if (end == first || value == 0) return false;
    port = static_cast<ULONG>(value);
    return true;
}

bool ParseVidPid(const std::wstring& id, USHORT& vid, USHORT& pid) {
    const auto v = id.find(L"VID_");
    const auto p = id.find(L"PID_");
    if (v == std::wstring::npos || p == std::wstring::npos || v + 8 > id.size() || p + 8 > id.size()) return false;
    try {
        vid = static_cast<USHORT>(std::stoul(id.substr(v + 4, 4), nullptr, 16));
        pid = static_cast<USHORT>(std::stoul(id.substr(p + 4, 4), nullptr, 16));
        return true;
    } catch (...) { return false; }
}

bool QueryRate(const std::wstring& id, ULONG port, UsbLinkEvidence& evidence) {
    DEVINST dev = 0;
    if (CM_Locate_DevNodeW(&dev, const_cast<LPWSTR>(id.c_str()), CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS) return false;
    DEVINST parent = 0;
    if (CM_Get_Parent(&parent, dev, 0) != CR_SUCCESS) return false;
    wchar_t hubId[MAX_DEVICE_ID_LEN]{};
    if (CM_Get_Device_IDW(parent, hubId, ARRAYSIZE(hubId), 0) != CR_SUCCESS) return false;
    auto path = FindHub(hubId);
    if (!path) return false;
    HANDLE hub = CreateFileW(path->c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hub == INVALID_HANDLE_VALUE) return false;
    struct Close { HANDLE h; ~Close() { CloseHandle(h); } } close{hub};

    USHORT vid = 0, pid = 0;
    if (!ParseVidPid(id, vid, pid)) return false;
    std::vector<BYTE> buffer(sizeof(USB_NODE_CONNECTION_INFORMATION_EX) + 256 * sizeof(USB_PIPE_INFO));
    auto* info = reinterpret_cast<USB_NODE_CONNECTION_INFORMATION_EX*>(buffer.data());
    info->ConnectionIndex = port;
    DWORD returned = 0;
    if (!DeviceIoControl(hub, IOCTL_USB_GET_NODE_CONNECTION_INFORMATION_EX, info,
        static_cast<DWORD>(buffer.size()), info, static_cast<DWORD>(buffer.size()), &returned, nullptr) ||
        returned < offsetof(USB_NODE_CONNECTION_INFORMATION_EX, PipeList) ||
        info->ConnectionStatus != DeviceConnected || info->DeviceDescriptor.idVendor != vid ||
        info->DeviceDescriptor.idProduct != pid) return false;

    USB_NODE_CONNECTION_INFORMATION_EX_V2 v2{};
    v2.ConnectionIndex = port;
    v2.Length = sizeof(v2);
    v2.SupportedUsbProtocols.ul = 0x7;
    returned = 0;
    if (DeviceIoControl(hub, IOCTL_USB_GET_NODE_CONNECTION_INFORMATION_EX_V2, &v2, sizeof(v2),
        &v2, sizeof(v2), &returned, nullptr) && returned >= sizeof(v2)) {
        if (v2.Flags.DeviceIsOperatingAtSuperSpeedPlusOrHigher) {
            evidence.rateState = 2; // Windows reports this class but does not distinguish 10/20 Gb/s.
            evidence.rateMbps = 10000;
            return true;
        }
        if (v2.Flags.DeviceIsOperatingAtSuperSpeedOrHigher) {
            evidence.rateState = 1;
            evidence.rateMbps = 5000;
            return true;
        }
    }
    // EX_V2 is unavailable on some Windows/driver combinations. EX's Speed field
    // is only sufficient to confirm USB 2.0 tiers; it cannot identify SuperSpeed.
    switch (info->Speed) {
    case UsbHighSpeed: evidence.rateState = 1; evidence.rateMbps = 480; return true;
    case UsbFullSpeed: evidence.rateState = 1; evidence.rateMbps = 12; return true;
    case UsbLowSpeed: evidence.rateState = 1; evidence.rateMbps = 2; return true;
    default: return false;
    }
}

} // namespace

UsbLinkEvidence QuerySingleIosUsbLinkEvidence() {
    UsbLinkEvidence result{};
    ULONG chars = 0;
    if (CM_Get_Device_ID_List_SizeW(&chars, nullptr, CM_GETIDLIST_FILTER_PRESENT) != CR_SUCCESS || chars == 0)
        return result;
    std::vector<wchar_t> ids(chars, L'\0');
    if (CM_Get_Device_ID_ListW(nullptr, ids.data(), chars, CM_GETIDLIST_FILTER_PRESENT) != CR_SUCCESS)
        return result;
    std::vector<std::wstring> candidates;
    for (const wchar_t* p = ids.data(); *p; p += wcslen(p) + 1) {
        DEVINST dev = 0;
        if (CM_Locate_DevNodeW(&dev, const_cast<LPWSTR>(p), CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS) continue;
        std::wstring name, location;
        if (!GetStringProperty(dev, DEVPKEY_Device_FriendlyName, name) ||
            name != L"Apple Mobile Device USB Composite Device" ||
            !GetStringProperty(dev, DEVPKEY_Device_LocationInfo, location)) continue;
        ULONG port = 0;
        if (ParsePort(location, port)) candidates.emplace_back(p);
    }
    if (candidates.size() != 1) return result;
    result.uniqueTarget = true;
    DEVINST dev = 0;
    if (CM_Locate_DevNodeW(&dev, candidates[0].data(), CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS) return result;
    std::wstring location;
    ULONG port = 0;
    if (!GetStringProperty(dev, DEVPKEY_Device_LocationInfo, location) || !ParsePort(location, port)) return result;
    QueryRate(candidates[0], port, result);
    return result;
}

} // namespace tetherxdr

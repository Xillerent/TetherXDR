#include "vdd/vdd_manager.h"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

namespace {
struct ActiveDisplayState {
    std::wstring gdiName;
    std::wstring deviceId;
    std::wstring friendlyName;
    LONG left = 0;
    LONG top = 0;
    DWORD width = 0;
    DWORD height = 0;
    DWORD refreshHz = 0;
    DWORD orientation = 0;
    DWORD bitsPerPixel = 0;
    DWORD stateFlags = 0;
};

std::vector<ActiveDisplayState> CaptureActiveDisplays() {
    std::vector<ActiveDisplayState> result;
    for (DWORD index = 0;; ++index) {
        DISPLAY_DEVICEW device{};
        device.cb = sizeof(device);
        if (!EnumDisplayDevicesW(nullptr, index, &device, 0)) break;
        if ((device.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) == 0) continue;

        DEVMODEW mode{};
        mode.dmSize = sizeof(mode);
        if (!EnumDisplaySettingsW(device.DeviceName, ENUM_CURRENT_SETTINGS, &mode)) continue;

        ActiveDisplayState state{};
        state.gdiName = device.DeviceName;
        state.deviceId = device.DeviceID;
        state.friendlyName = device.DeviceString;
        state.left = mode.dmPosition.x;
        state.top = mode.dmPosition.y;
        state.width = mode.dmPelsWidth;
        state.height = mode.dmPelsHeight;
        state.refreshHz = mode.dmDisplayFrequency;
        state.orientation = mode.dmDisplayOrientation;
        state.bitsPerPixel = mode.dmBitsPerPel;
        state.stateFlags = device.StateFlags;
        result.push_back(std::move(state));
    }
    std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
        return a.gdiName < b.gdiName;
    });
    return result;
}

bool SameTopology(const std::vector<ActiveDisplayState>& a, const std::vector<ActiveDisplayState>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].gdiName != b[i].gdiName || a[i].deviceId != b[i].deviceId ||
            a[i].friendlyName != b[i].friendlyName || a[i].left != b[i].left || a[i].top != b[i].top ||
            a[i].width != b[i].width || a[i].height != b[i].height ||
            a[i].refreshHz != b[i].refreshHz || a[i].orientation != b[i].orientation ||
            a[i].bitsPerPixel != b[i].bitsPerPixel || a[i].stateFlags != b[i].stateFlags) return false;
    }
    return true;
}

bool IsMttVdd(const ActiveDisplayState& display) {
    return CompareStringOrdinal(display.deviceId.c_str(), static_cast<int>(display.deviceId.size()),
                                L"Root\\MttVDD", -1, TRUE) == CSTR_EQUAL;
}

bool SamePhysicalDisplays(const std::vector<ActiveDisplayState>& before,
                          const std::vector<ActiveDisplayState>& during) {
    std::vector<ActiveDisplayState> beforePhysical, duringPhysical;
    std::copy_if(before.begin(), before.end(), std::back_inserter(beforePhysical),
                 [](const auto& d) { return !IsMttVdd(d); });
    std::copy_if(during.begin(), during.end(), std::back_inserter(duringPhysical),
                 [](const auto& d) { return !IsMttVdd(d); });
    return SameTopology(beforePhysical, duringPhysical);
}

bool SavedTopologyExcludesMttVdd() {
    UINT32 pathCount = 0, modeCount = 0;
    if (GetDisplayConfigBufferSizes(QDC_DATABASE_CURRENT, &pathCount, &modeCount) != ERROR_SUCCESS) return false;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
    DISPLAYCONFIG_TOPOLOGY_ID topology{};
    if (QueryDisplayConfig(QDC_DATABASE_CURRENT, &pathCount, paths.data(), &modeCount,
                           modes.data(), &topology) != ERROR_SUCCESS || pathCount == 0) return false;

    for (UINT32 i = 0; i < pathCount; ++i) {
        DISPLAYCONFIG_TARGET_DEVICE_NAME name{};
        name.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
        name.header.size = sizeof(name);
        name.header.adapterId = paths[i].targetInfo.adapterId;
        name.header.id = paths[i].targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&name.header) != ERROR_SUCCESS) return false;
        if (CompareStringOrdinal(name.monitorFriendlyDeviceName, -1, L"VDD by MTT", -1, TRUE) == CSTR_EQUAL) return false;
    }
    return true;
}

void PrintDisplays(const wchar_t* heading, const std::vector<ActiveDisplayState>& displays) {
    std::wcout << heading << L" (" << displays.size() << L" active display(s)):\n";
    for (const auto& d : displays) {
        std::wcout << L"  " << d.gdiName << L" | " << d.friendlyName << L" | "
                   << d.width << L"x" << d.height << L"@" << d.refreshHz << L"Hz | origin "
                   << d.left << L"," << d.top << L" | id=" << d.deviceId << L"\n";
    }
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc != 2 || std::wstring(argv[1]) != L"--run-live") {
        std::wcerr << L"This test changes the active display topology temporarily. Run only when ready: vdd_smoke.exe --run-live\n";
        return 2;
    }

    tetherxdr::VddManager manager;
    if (!manager.IsDriverInstalled()) {
        std::wcerr << L"No present display adapter advertises the exact Root\\MttVDD hardware ID.\n";
        return 3;
    }
    if (!manager.IsPipeWritable()) {
        std::wcerr << L"The MttVDD control pipe did not accept a harmless PING write.\n";
        return 4;
    }
    std::wstring vddInstanceId;
    DWORD vddProblemCode = 0;
    if (!manager.GetDriverDeviceInfo(vddInstanceId, vddProblemCode) || vddProblemCode != 0) {
        std::wcerr << L"Cannot identify a healthy MttVDD PnP instance for topology isolation.\n";
        return 4;
    }
    if (manager.PingPipe()) {
        std::wcout << L"MttVDD PING reply: PONG\n";
    } else {
        std::wcout << L"MttVDD accepted PING but returned no verified PONG; proceeding to validate via display enumeration.\n";
    }

    const auto before = CaptureActiveDisplays();
    if (before.empty()) {
        std::wcerr << L"Cannot test restoration because Windows reports no active display paths.\n";
        return 5;
    }
    PrintDisplays(L"Before idle cleanup", before);
    if (!manager.EnsureVirtualDisplayDetached() || !SavedTopologyExcludesMttVdd()) {
        std::wcerr << L"Could not save the idle topology without MttVDD.\n";
        return 6;
    }

    tetherxdr::AppConfig cfg{};
    cfg.width = 2420;
    cfg.height = 1668;
    cfg.refresh_hz = 120;
    cfg.mirror_mode = false;
    cfg.color_space = tetherxdr::ColorSpace::DisplayP3Sdr;

    tetherxdr::MonitorTargetInfo target{};
    const bool activated = manager.ActivateVirtualDisplay(cfg, target);
    bool activationValid = activated && target.found && target.width == cfg.width &&
        target.height == cfg.height && target.refresh_hz == cfg.refresh_hz &&
        target.device_name.find(L"DISPLAY") != std::wstring::npos;
    if (activated) {
        std::wcout << L"Activated MttVDD: " << target.device_name << L" | " << target.width << L"x"
                   << target.height << L"@" << target.refresh_hz << L"Hz | " << target.friendly_name << L"\n";
    } else {
        std::wcerr << L"MttVDD activation failed.\n";
    }

    const auto during = CaptureActiveDisplays();
    const bool physicalDisplaysPreserved = SamePhysicalDisplays(before, during);
    if (!physicalDisplaysPreserved) {
        std::wcerr << L"VDD activation changed a non-MttVDD display or re-enabled a previously disconnected display.\n";
        PrintDisplays(L"During activation", during);
    }

    const bool attachmentWasTemporary = SavedTopologyExcludesMttVdd();
    if (!attachmentWasTemporary) std::wcerr << L"The saved boot topology contains the session display.\n";

    // Always remove the session display even when activation returned an unexpected mode.
    const bool restored = manager.DeactivateVirtualDisplay();
    const auto after = CaptureActiveDisplays();
    PrintDisplays(L"After restoration", after);
    const bool topologyRestored = SamePhysicalDisplays(before, after) &&
        std::none_of(after.begin(), after.end(), IsMttVdd) && SavedTopologyExcludesMttVdd();
    if (!topologyRestored) std::wcerr << L"MttVDD remains attached or a non-MttVDD display changed.\n";
    if (!restored) std::wcerr << L"VddManager reported an error while restoring prior driver/topology state.\n";

    const bool passed = activationValid && physicalDisplaysPreserved && attachmentWasTemporary && restored && topologyRestored;
    std::wcout << (passed ? L"VDD lifecycle smoke test PASSED.\n" : L"VDD lifecycle smoke test FAILED.\n");
    return passed ? 0 : 1;
}

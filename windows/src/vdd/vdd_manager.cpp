#include "vdd/vdd_manager.h"
#include "core/logger.h"

#include <setupapi.h>
#include <cfgmgr32.h>
#include <algorithm>
#include <cwctype>
#include <cstring>
#include <limits>
#include <thread>
#include <chrono>

#pragma comment(lib, "setupapi.lib")

namespace tetherxdr {

static constexpr const wchar_t* kVddPipeName = L"\\\\.\\pipe\\MTTVirtualDisplayPipe";

static bool EqualOrdinalInsensitive(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()), b.c_str(),
                                static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

static bool ContainsOrdinalInsensitive(const std::wstring& value, const std::wstring& needle) {
    return std::search(value.begin(), value.end(), needle.begin(), needle.end(),
        [](wchar_t a, wchar_t b) { return std::towlower(a) == std::towlower(b); }) != value.end();
}

static std::vector<std::wstring> FindMttVddHardwareIds() {
    std::vector<std::wstring> ids;
    HDEVINFO devices = SetupDiGetClassDevsW(nullptr, nullptr, nullptr,
                                            DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (devices == INVALID_HANDLE_VALUE) return ids;

    for (DWORD index = 0;; ++index) {
        SP_DEVINFO_DATA info{};
        info.cbSize = sizeof(info);
        if (!SetupDiEnumDeviceInfo(devices, index, &info)) break;

        DWORD bytes = 0;
        SetupDiGetDeviceRegistryPropertyW(devices, &info, SPDRP_HARDWAREID, nullptr, nullptr, 0, &bytes);
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || bytes < sizeof(wchar_t)) continue;
        std::vector<wchar_t> hardwareIds(bytes / sizeof(wchar_t) + 1, L'\0');
        if (!SetupDiGetDeviceRegistryPropertyW(devices, &info, SPDRP_HARDWAREID, nullptr,
                                               reinterpret_cast<PBYTE>(hardwareIds.data()), bytes, nullptr)) continue;

        for (const wchar_t* id = hardwareIds.data(); *id; id += wcslen(id) + 1) {
            if (EqualOrdinalInsensitive(id, L"Root\\MttVDD")) {
                ids.emplace_back(id);
                break;
            }
        }
    }

    SetupDiDestroyDeviceInfoList(devices);
    return ids;
}

VddManager::~VddManager() {
    if (session_display_owned_ || mirror_topology_changed_) {
        DeactivateVirtualDisplay();
    }
}

bool VddManager::IsDriverInstalled() const {
    return !FindMttVddHardwareIds().empty();
}

bool VddManager::GetDriverDeviceInfo(std::wstring& instanceId, DWORD& problemCode) const {
    instanceId.clear();
    problemCode = 0;
    HDEVINFO devices = SetupDiGetClassDevsW(nullptr, nullptr, nullptr,
                                            DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (devices == INVALID_HANDLE_VALUE) return false;

    bool found = false;
    for (DWORD index = 0;; ++index) {
        SP_DEVINFO_DATA info{};
        info.cbSize = sizeof(info);
        if (!SetupDiEnumDeviceInfo(devices, index, &info)) break;

        DWORD bytes = 0;
        SetupDiGetDeviceRegistryPropertyW(devices, &info, SPDRP_HARDWAREID, nullptr, nullptr, 0, &bytes);
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || bytes < sizeof(wchar_t)) continue;
        std::vector<wchar_t> hardwareIds(bytes / sizeof(wchar_t) + 1, L'\0');
        if (!SetupDiGetDeviceRegistryPropertyW(devices, &info, SPDRP_HARDWAREID, nullptr,
                                               reinterpret_cast<PBYTE>(hardwareIds.data()), bytes, nullptr)) continue;

        bool isMttVdd = false;
        for (const wchar_t* id = hardwareIds.data(); *id; id += wcslen(id) + 1) {
            if (EqualOrdinalInsensitive(id, L"Root\\MttVDD")) {
                isMttVdd = true;
                break;
            }
        }
        if (!isMttVdd) continue;

        DWORD instanceChars = 0;
        SetupDiGetDeviceInstanceIdW(devices, &info, nullptr, 0, &instanceChars);
        if (GetLastError() == ERROR_INSUFFICIENT_BUFFER && instanceChars > 1) {
            std::vector<wchar_t> instance(instanceChars);
            if (SetupDiGetDeviceInstanceIdW(devices, &info, instance.data(), instanceChars, nullptr)) {
                instanceId.assign(instance.data());
            }
        }

        ULONG status = 0;
        ULONG cmProblemCode = 0;
        if (CM_Get_DevNode_Status(&status, &cmProblemCode, info.DevInst, 0) == CR_SUCCESS) {
            problemCode = cmProblemCode;
        }
        found = !instanceId.empty();
        break;
    }

    SetupDiDestroyDeviceInfoList(devices);
    return found;
}

bool VddManager::IsPipeWritable() const {
    // The bundled 25.7.23 binary accepts PING but has been observed to return no response bytes.
    // A successful write only proves the pipe accepted the request; activation is validated separately by output enumeration.
    return SendPipeCommand(L"PING");
}

bool VddManager::SendPipeCommand(const std::wstring& cmd, std::wstring* response) const {
    if (response) response->clear();
    if (!WaitNamedPipeW(kVddPipeName, 500)) return false;
    HANDLE hPipe = CreateFileW(kVddPipeName, GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                               OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (hPipe == INVALID_HANDLE_VALUE) return false;

    // Each operation owns its event and waits for cancellation before leaving scope.
    const auto transfer = [hPipe](bool reading, void* data, DWORD length, DWORD& transferred) {
        OVERLAPPED operation{};
        operation.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!operation.hEvent) return false;
        BOOL ok = reading ? ReadFile(hPipe, data, length, &transferred, &operation)
                          : WriteFile(hPipe, data, length, &transferred, &operation);
        if (!ok && GetLastError() == ERROR_IO_PENDING) {
            const DWORD wait = WaitForSingleObject(operation.hEvent, 500);
            if (wait != WAIT_OBJECT_0) {
                CancelIoEx(hPipe, &operation);
                GetOverlappedResult(hPipe, &operation, &transferred, TRUE);
                ok = FALSE;
            } else {
                ok = GetOverlappedResult(hPipe, &operation, &transferred, FALSE);
            }
        }
        CloseHandle(operation.hEvent);
        return ok == TRUE;
    };
    DWORD mode = PIPE_READMODE_MESSAGE;
    SetNamedPipeHandleState(hPipe, &mode, nullptr, nullptr);
    DWORD written = 0;
    const DWORD byteLen = static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t));
    bool ok = transfer(false, const_cast<wchar_t*>(cmd.c_str()), byteLen, written) && written == byteLen;
    if (ok && response) {
        char buf[1024]{};
        DWORD readBytes = 0;
        ok = transfer(true, buf, sizeof(buf) - 1, readBytes);
        if (ok) {
            response->reserve(readBytes);
            for (DWORD i = 0; i < readBytes; ++i) response->push_back(static_cast<unsigned char>(buf[i]));
        }
    }
    CloseHandle(hPipe);
    return ok == TRUE;
}

bool VddManager::PingPipe() const {
    std::wstring resp;
    return SendPipeCommand(L"PING", &resp) && EqualOrdinalInsensitive(resp, L"PONG");
}

MonitorTargetInfo VddManager::FindVirtualMonitor() const {
    return FindVirtualMonitor(true);
}

bool VddManager::RefreshVirtualMonitorRect(const std::wstring& deviceName, RECT& outRect) const {
    if (deviceName.empty()) return false;
    outRect = {};
    struct SearchContext {
        const std::wstring* deviceName;
        RECT* rect;
        bool found = false;
    } context{&deviceName, &outRect, false};

    const auto callback = [](HMONITOR monitor, HDC, LPRECT, LPARAM data) -> BOOL {
        auto* context = reinterpret_cast<SearchContext*>(data);
        MONITORINFOEXW info{};
        info.cbSize = sizeof(info);
        if (!GetMonitorInfoW(monitor, &info) ||
            CompareStringOrdinal(info.szDevice, -1, context->deviceName->c_str(), -1, TRUE) != CSTR_EQUAL) {
            return TRUE;
        }
        *context->rect = info.rcMonitor;
        context->found = true;
        return TRUE;
    };

    return EnumDisplayMonitors(nullptr, nullptr, callback, reinterpret_cast<LPARAM>(&context)) != FALSE &&
           context.found;
}

bool VddManager::ApplyVirtualDisplayPlacement(VirtualDisplayPlacement placement,
                                              const std::wstring& deviceName,
                                              const POINT* rememberedPosition,
                                              POINT* appliedPosition) {
    if (appliedPosition) *appliedPosition = {};
    if (placement == VirtualDisplayPlacement::WindowsManaged) {
        DEVMODEW current{};
        current.dmSize = sizeof(current);
        if (EnumDisplaySettingsW(deviceName.c_str(), ENUM_CURRENT_SETTINGS, &current) && appliedPosition) {
            *appliedPosition = {current.dmPosition.x, current.dmPosition.y};
        }
        return true;
    }
    if (deviceName.empty() ||
        (placement == VirtualDisplayPlacement::Remember && rememberedPosition == nullptr)) return false;

    DEVMODEW virtualMode{};
    virtualMode.dmSize = sizeof(virtualMode);
    if (!EnumDisplaySettingsW(deviceName.c_str(), ENUM_CURRENT_SETTINGS, &virtualMode) ||
        virtualMode.dmPelsWidth == 0 || virtualMode.dmPelsHeight == 0) return false;

    POINT target{};
    if (placement == VirtualDisplayPlacement::Remember) {
        target = *rememberedPosition;
    } else if (placement == VirtualDisplayPlacement::LeftOfPrimary) {
        struct PrimaryContext { RECT rect{}; bool found = false; } primary;
        const auto callback = [](HMONITOR monitor, HDC, LPRECT, LPARAM data) -> BOOL {
            auto* context = reinterpret_cast<PrimaryContext*>(data);
            MONITORINFO info{};
            info.cbSize = sizeof(info);
            if (GetMonitorInfoW(monitor, &info) && (info.dwFlags & MONITORINFOF_PRIMARY)) {
                context->rect = info.rcMonitor;
                context->found = true;
                return FALSE;
            }
            return TRUE;
        };
        EnumDisplayMonitors(nullptr, nullptr, callback, reinterpret_cast<LPARAM>(&primary));
        if (!primary.found) return false;
        const int64_t left = static_cast<int64_t>(primary.rect.left) - virtualMode.dmPelsWidth;
        if (left < std::numeric_limits<LONG>::min() || left > std::numeric_limits<LONG>::max()) return false;
        target.x = static_cast<LONG>(left);
        target.y = primary.rect.top;
    } else {
        return false;
    }

    // A clone shares a display-config source across multiple active targets.
    // Separate sources can also overlap geometrically, so check them separately.
    std::vector<DISPLAYCONFIG_PATH_INFO> paths;
    std::vector<DISPLAYCONFIG_MODE_INFO> modes;
    if (!CaptureDisplayConfig(paths, modes)) return false;
    size_t sourceTargets = 0;
    for (const auto& path : paths) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
        source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        source.header.size = sizeof(source);
        source.header.adapterId = path.sourceInfo.adapterId;
        source.header.id = path.sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS) return false;
        if (EqualOrdinalInsensitive(source.viewGdiDeviceName, deviceName)) ++sourceTargets;
    }
    if (sourceTargets != 1) {
        TXDR_LOG_WARN("Display placement skipped for a cloned or unresolved display source.");
        return false;
    }
    // Preserve the user's topology when independent desktop rectangles overlap.
    std::vector<RECT> occupied;
    for (DWORD index = 0;; ++index) {
        DISPLAY_DEVICEW display{};
        display.cb = sizeof(display);
        if (!EnumDisplayDevicesW(nullptr, index, &display, 0)) break;
        if ((display.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) == 0 ||
            EqualOrdinalInsensitive(display.DeviceName, deviceName)) continue;
        DEVMODEW other{};
        other.dmSize = sizeof(other);
        if (!EnumDisplaySettingsW(display.DeviceName, ENUM_CURRENT_SETTINGS, &other)) return false;
        const int64_t currentRight = static_cast<int64_t>(virtualMode.dmPosition.x) + virtualMode.dmPelsWidth;
        const int64_t currentBottom = static_cast<int64_t>(virtualMode.dmPosition.y) + virtualMode.dmPelsHeight;
        const bool currentlyOverlapping = virtualMode.dmPosition.x <
                static_cast<int64_t>(other.dmPosition.x) + other.dmPelsWidth &&
            other.dmPosition.x < currentRight && virtualMode.dmPosition.y <
                static_cast<int64_t>(other.dmPosition.y) + other.dmPelsHeight &&
            other.dmPosition.y < currentBottom;
        if (currentlyOverlapping) {
            TXDR_LOG_WARN("Display placement skipped because independent desktop rectangles overlap.");
            return false;
        }
        occupied.push_back({other.dmPosition.x, other.dmPosition.y,
            static_cast<LONG>(static_cast<int64_t>(other.dmPosition.x) + other.dmPelsWidth),
            static_cast<LONG>(static_cast<int64_t>(other.dmPosition.y) + other.dmPelsHeight)});
    }
    for (;;) {
        const int64_t right = static_cast<int64_t>(target.x) + virtualMode.dmPelsWidth;
        const int64_t bottom = static_cast<int64_t>(target.y) + virtualMode.dmPelsHeight;
        if (right > std::numeric_limits<LONG>::max() || bottom > std::numeric_limits<LONG>::max()) return false;
        const auto overlap = std::find_if(occupied.begin(), occupied.end(), [&](const RECT& existing) {
            return existing.left < right && target.x < existing.right && existing.top < bottom && target.y < existing.bottom;
        });
        if (overlap == occupied.end()) break;
        if (placement != VirtualDisplayPlacement::LeftOfPrimary) {
            TXDR_LOG_WARN("Rejected virtual display placement because it would overlap another attached display.");
            return false;
        }
        // Keep physical monitors stationary by placing the virtual screen past an occupied left slot.
        const int64_t left = static_cast<int64_t>(overlap->left) - virtualMode.dmPelsWidth;
        if (left < std::numeric_limits<LONG>::min()) return false;
        target.x = static_cast<LONG>(left);
    }

    if (virtualMode.dmPosition.x == target.x && virtualMode.dmPosition.y == target.y) {
        if (appliedPosition) *appliedPosition = target;
        return true;
    }
    virtualMode.dmPosition.x = target.x;
    virtualMode.dmPosition.y = target.y;
    virtualMode.dmFields = DM_POSITION;
    const LONG result = ChangeDisplaySettingsExW(deviceName.c_str(), &virtualMode, nullptr, 0, nullptr);
    if (result != DISP_CHANGE_SUCCESSFUL) {
        TXDR_LOG_WARN("Could not apply virtual display position: " + std::to_string(result));
        return false;
    }
    RECT actual{};
    if (!RefreshVirtualMonitorRect(deviceName, actual) || actual.left != target.x || actual.top != target.y) {
        TXDR_LOG_WARN("Windows did not move the virtual display to the requested desktop coordinates.");
        return false;
    }
    if (appliedPosition) *appliedPosition = target;
    TXDR_LOG_INFO("Virtual display positioned at (" + std::to_string(actual.left) + ", " + std::to_string(actual.top) + ").");
    return true;
}

MonitorTargetInfo VddManager::FindVirtualMonitor(bool requireAttached) const {
    MonitorTargetInfo info{};
    const std::vector<std::wstring> mttIds = FindMttVddHardwareIds();
    if (mttIds.empty()) return info;
    DWORD idx = 0;
    DISPLAY_DEVICEW dd{};
    dd.cb = sizeof(dd);

    while (EnumDisplayDevicesW(nullptr, idx++, &dd, 0)) {
        std::wstring drv(dd.DeviceString);
        const std::wstring instanceId(dd.DeviceID);
        const bool isVdd = std::any_of(mttIds.begin(), mttIds.end(), [&](const std::wstring& id) {
            return EqualOrdinalInsensitive(id, instanceId);
        });
        bool isAttached = (dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) != 0;

        if (isVdd && (isAttached || !requireAttached)) {
            DEVMODEW dm{};
            dm.dmSize = sizeof(dm);
            bool hasMode = EnumDisplaySettingsW(dd.DeviceName, ENUM_CURRENT_SETTINGS, &dm) != FALSE;
            if (!hasMode) {
                dm = {};
                dm.dmSize = sizeof(dm);
                hasMode = EnumDisplaySettingsW(dd.DeviceName, ENUM_REGISTRY_SETTINGS, &dm) != FALSE;
            }
            info.found = true;
            info.device_name = dd.DeviceName;
            info.friendly_name = drv;
            if (hasMode) {
                info.desktop_rect.left = dm.dmPosition.x;
                info.desktop_rect.top = dm.dmPosition.y;
                info.desktop_rect.right = dm.dmPosition.x + static_cast<LONG>(dm.dmPelsWidth);
                info.desktop_rect.bottom = dm.dmPosition.y + static_cast<LONG>(dm.dmPelsHeight);
                info.width = dm.dmPelsWidth;
                info.height = dm.dmPelsHeight;
                info.refresh_hz = dm.dmDisplayFrequency;
            }
            return info;
        }
        dd.cb = sizeof(dd);
    }
    return info;
}

bool VddManager::SetDisplayModeWin32(const std::wstring& deviceName, uint16_t width, uint16_t height, uint16_t hz) {
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (!EnumDisplaySettingsW(deviceName.c_str(), ENUM_CURRENT_SETTINGS, &dm)) return false;

    // Place only the MttVDD output. Disconnected internal panels stay disconnected.
    LONG rightMost = 0;
    for (DWORD index = 0;; ++index) {
        DISPLAY_DEVICEW display{};
        display.cb = sizeof(display);
        if (!EnumDisplayDevicesW(nullptr, index, &display, 0)) break;
        if ((display.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) == 0 ||
            EqualOrdinalInsensitive(display.DeviceName, deviceName)) continue;
        DEVMODEW active{};
        active.dmSize = sizeof(active);
        if (EnumDisplaySettingsW(display.DeviceName, ENUM_CURRENT_SETTINGS, &active)) {
            rightMost = std::max(rightMost, active.dmPosition.x + static_cast<LONG>(active.dmPelsWidth));
        }
    }
    dm.dmPosition.x = rightMost;
    dm.dmPosition.y = 0;
    dm.dmPelsWidth = width;
    dm.dmPelsHeight = height;
    dm.dmDisplayFrequency = hz;
    dm.dmFields |= DM_POSITION | DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;

    // Apply only this display's current-session mode. Do not request a global EXTEND/CLONE topology.
    LONG res = ChangeDisplaySettingsExW(deviceName.c_str(), &dm, nullptr, 0, nullptr);
    if (res == DISP_CHANGE_SUCCESSFUL) {
        TXDR_LOG_INFO("Applied virtual display mode: " + std::to_string(width) + "x" +
                      std::to_string(height) + "@" + std::to_string(hz) + "Hz");
        return true;
    }
    TXDR_LOG_WARN("ChangeDisplaySettingsExW returned " + std::to_string(res));
    return false;
}

bool VddManager::CaptureDisplayConfig(std::vector<DISPLAYCONFIG_PATH_INFO>& paths,
                                      std::vector<DISPLAYCONFIG_MODE_INFO>& modes) const {
    UINT32 pathCount = 0, modeCount = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS) return false;
    paths.assign(pathCount, {});
    modes.assign(modeCount, {});
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(),
                           &modeCount, modes.data(), nullptr) != ERROR_SUCCESS || pathCount == 0) {
        paths.clear();
        modes.clear();
        return false;
    }
    paths.resize(pathCount);
    modes.resize(modeCount);
    return true;
}

bool VddManager::AttachVirtualDisplayPath(const std::wstring& deviceName) {
    std::vector<DISPLAYCONFIG_PATH_INFO> paths;
    std::vector<DISPLAYCONFIG_MODE_INFO> modes;
    if (!CaptureDisplayConfig(paths, modes)) return false;

    UINT32 allPathCount = 0, allModeCount = 0;
    if (GetDisplayConfigBufferSizes(QDC_ALL_PATHS, &allPathCount, &allModeCount) != ERROR_SUCCESS) return false;
    std::vector<DISPLAYCONFIG_PATH_INFO> allPaths(allPathCount);
    std::vector<DISPLAYCONFIG_MODE_INFO> allModes(allModeCount);
    if (QueryDisplayConfig(QDC_ALL_PATHS, &allPathCount, allPaths.data(),
                           &allModeCount, allModes.data(), nullptr) != ERROR_SUCCESS) return false;
    allPaths.resize(allPathCount);
    allModes.resize(allModeCount);

    bool foundAvailableVdd = false;
    for (auto candidate : allPaths) {
        if (!candidate.targetInfo.targetAvailable || (candidate.flags & DISPLAYCONFIG_PATH_ACTIVE)) continue;
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
        source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        source.header.size = sizeof(source);
        source.header.adapterId = candidate.sourceInfo.adapterId;
        source.header.id = candidate.sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS ||
            !EqualOrdinalInsensitive(source.viewGdiDeviceName, deviceName)) continue;

        // The GDI source name is the MttVDD device selected through its Root\MttVDD
        // hardware ID. Add this target only; preserve all currently active paths.
        candidate.flags |= DISPLAYCONFIG_PATH_ACTIVE;
        candidate.sourceInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
        candidate.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
        paths.push_back(candidate);
        foundAvailableVdd = true;
        break;
    }
    if (!foundAvailableVdd) {
        TXDR_LOG_WARN("No targetAvailable CCD path matched the selected MttVDD GDI output.");
        return false;
    }

    const UINT32 flags = SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES;
    LONG result = SetDisplayConfig(static_cast<UINT32>(paths.size()), paths.data(),
        static_cast<UINT32>(modes.size()), modes.data(), flags | SDC_VALIDATE);
    if (result != ERROR_SUCCESS) {
        TXDR_LOG_WARN("Windows rejected the MttVDD-only CCD path validation: " + std::to_string(result));
        return false;
    }
    result = SetDisplayConfig(static_cast<UINT32>(paths.size()), paths.data(),
        static_cast<UINT32>(modes.size()), modes.data(), flags | SDC_APPLY);
    if (result != ERROR_SUCCESS) {
        TXDR_LOG_WARN("Windows could not attach the MttVDD-only CCD path: " + std::to_string(result));
        return false;
    }
    return true;
}

bool VddManager::SaveDetachedTopology(const std::wstring& deviceName) const {
    std::vector<DISPLAYCONFIG_PATH_INFO> paths;
    std::vector<DISPLAYCONFIG_MODE_INFO> modes;
    if (!CaptureDisplayConfig(paths, modes)) return false;

    std::vector<DISPLAYCONFIG_PATH_INFO> remainingPaths;
    std::vector<DISPLAYCONFIG_MODE_INFO> remainingModes;
    std::vector<UINT32> remap(modes.size(), DISPLAYCONFIG_PATH_MODE_IDX_INVALID);
    auto remapMode = [&](UINT32& index) {
        if (index == DISPLAYCONFIG_PATH_MODE_IDX_INVALID || index >= modes.size()) return;
        if (remap[index] == DISPLAYCONFIG_PATH_MODE_IDX_INVALID) {
            remap[index] = static_cast<UINT32>(remainingModes.size());
            remainingModes.push_back(modes[index]);
        }
        index = remap[index];
    };

    for (auto path : paths) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
        source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        source.header.size = sizeof(source);
        source.header.adapterId = path.sourceInfo.adapterId;
        source.header.id = path.sourceInfo.id;
        const LONG nameResult = DisplayConfigGetDeviceInfo(&source.header);
        DISPLAYCONFIG_TARGET_DEVICE_NAME target{};
        target.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
        target.header.size = sizeof(target);
        target.header.adapterId = path.targetInfo.adapterId;
        target.header.id = path.targetInfo.id;
        const LONG targetResult = DisplayConfigGetDeviceInfo(&target.header);
        const bool isVddSource = nameResult == ERROR_SUCCESS &&
            EqualOrdinalInsensitive(source.viewGdiDeviceName, deviceName);
        const bool isVddTarget = targetResult == ERROR_SUCCESS &&
            (EqualOrdinalInsensitive(target.monitorFriendlyDeviceName, L"VDD by MTT") ||
             ContainsOrdinalInsensitive(target.monitorDevicePath, L"MTTVDD"));
        if (isVddSource && isVddTarget) continue;
        // A cloned physical target can share the VDD source.
        if (isVddSource && targetResult != ERROR_SUCCESS) return false;
        remapMode(path.sourceInfo.modeInfoIdx);
        remapMode(path.targetInfo.modeInfoIdx);
        remainingPaths.push_back(path);
    }

    if (remainingPaths.empty()) return false;
    // Keep a physical-only configuration in the CCD database. Attach and mode changes
    // during a stream are temporary, so they cannot become the next boot topology.
    const LONG result = SetDisplayConfig(static_cast<UINT32>(remainingPaths.size()), remainingPaths.data(),
        static_cast<UINT32>(remainingModes.size()), remainingModes.data(),
        SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_SAVE_TO_DATABASE);
    if (result != ERROR_SUCCESS) {
        TXDR_LOG_WARN("Could not detach only the MttVDD display path: " + std::to_string(result));
        return false;
    }
    return true;
}

bool VddManager::SetMirrorTopology() {
    // Explicit mirror opt-in retains the legacy Windows clone behavior. Default extend
    // activation never calls this system-wide topology shortcut.
    if (!CaptureDisplayConfig(mirror_original_paths_, mirror_original_modes_)) return false;
    const LONG res = SetDisplayConfig(0, nullptr, 0, nullptr, SDC_APPLY | SDC_TOPOLOGY_CLONE);
    if (res != ERROR_SUCCESS) {
        mirror_original_paths_.clear();
        mirror_original_modes_.clear();
        return false;
    }
    if (!CaptureDisplayConfig(mirror_applied_paths_, mirror_applied_modes_)) {
        SetDisplayConfig(static_cast<UINT32>(mirror_original_paths_.size()), mirror_original_paths_.data(),
            static_cast<UINT32>(mirror_original_modes_.size()), mirror_original_modes_.data(),
            SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES);
        mirror_original_paths_.clear();
        mirror_original_modes_.clear();
        return false;
    }
    mirror_topology_changed_ = true;
    return true;
}

bool VddManager::RestoreMirrorTopologyIfUnchanged() {
    if (!mirror_topology_changed_) return true;
    std::vector<DISPLAYCONFIG_PATH_INFO> currentPaths;
    std::vector<DISPLAYCONFIG_MODE_INFO> currentModes;
    if (!CaptureDisplayConfig(currentPaths, currentModes)) return false;
    const bool unchanged = currentPaths.size() == mirror_applied_paths_.size() &&
        currentModes.size() == mirror_applied_modes_.size() &&
        std::memcmp(currentPaths.data(), mirror_applied_paths_.data(), currentPaths.size() * sizeof(currentPaths[0])) == 0 &&
        std::memcmp(currentModes.data(), mirror_applied_modes_.data(), currentModes.size() * sizeof(currentModes[0])) == 0;
    if (!unchanged) {
        TXDR_LOG_INFO("Windows display topology changed after mirror was enabled; preserving the user's later topology.");
        mirror_topology_changed_ = false;
        return true;
    }
    const LONG res = SetDisplayConfig(
        static_cast<UINT32>(mirror_original_paths_.size()), mirror_original_paths_.data(),
        static_cast<UINT32>(mirror_original_modes_.size()), mirror_original_modes_.data(),
        SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES);
    if (res != ERROR_SUCCESS) {
        TXDR_LOG_WARN("Could not restore the pre-mirror display topology: " + std::to_string(res));
        return false;
    }
    mirror_topology_changed_ = false;
    mirror_original_paths_.clear();
    mirror_original_modes_.clear();
    mirror_applied_paths_.clear();
    mirror_applied_modes_.clear();
    return true;
}

bool VddManager::ActivateVirtualDisplay(const AppConfig& cfg, MonitorTargetInfo& outTarget) {
    outTarget = {};
    if (!session_display_owned_ && !EnsureVirtualDisplayDetached()) return false;

    const auto target = FindVirtualMonitor(false);
    if (!target.found) {
        TXDR_LOG_WARN("No output from the exact MttVDD device is available for this session.");
        return false;
    }

    // Keep the installed monitor available for CCD to attach. MttVDD 25.7.23
    // maps count zero to one on startup, and changing the count reloads the driver.
    session_display_owned_ = true;
    if (!ApplyDisplayMode(cfg, outTarget)) {
        TXDR_LOG_WARN("MttVDD activation failed; removing the session display.");
        DeactivateVirtualDisplay();
        outTarget = {};
        return false;
    }
    return true;
}

bool VddManager::ApplyDisplayMode(const AppConfig& cfg, MonitorTargetInfo& outTarget) {
    if (!RestoreMirrorTopologyIfUnchanged()) return false;

    auto mon = FindVirtualMonitor();
    if (!mon.found) {
        mon = FindVirtualMonitor(false);
        if (!mon.found || !AttachVirtualDisplayPath(mon.device_name)) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        mon = FindVirtualMonitor();
        if (!mon.found) return false;
    }

    if (!cfg.mirror_mode && (mon.width != cfg.width || mon.height != cfg.height || mon.refresh_hz != cfg.refresh_hz)) {
        if (!SetDisplayModeWin32(mon.device_name, cfg.width, cfg.height, cfg.refresh_hz)) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        mon = FindVirtualMonitor();
        if (!mon.found || mon.width != cfg.width || mon.height != cfg.height || mon.refresh_hz != cfg.refresh_hz) {
            TXDR_LOG_WARN("Windows did not switch the MttVDD output to the requested dimensions and refresh rate.");
            return false;
        }
    }

    if (cfg.mirror_mode) {
        if (!SetMirrorTopology()) {
            TXDR_LOG_WARN("Windows could not apply the explicitly requested clone topology.");
            return false;
        }
        mon = FindVirtualMonitor();
        if (!mon.found) return false;
    }
    outTarget = mon;
    return true;
}

bool VddManager::DeactivateVirtualDisplay() {
    if (!session_display_owned_ && !mirror_topology_changed_) return true;
    const bool restored = RestoreMirrorTopologyIfUnchanged();
    return EnsureVirtualDisplayDetached() && restored;
}

bool VddManager::EnsureVirtualDisplayDetached(bool requireTarget) {
    const auto target = FindVirtualMonitor(false);
    if (!target.found) {
        session_display_owned_ = false;
        detached_topology_saved_ = false;
        return !requireTarget;
    }
    if (!session_display_owned_ && detached_topology_saved_ && !FindVirtualMonitor().found) return true;

    if (!SaveDetachedTopology(target.device_name)) return false;
    for (int attempt = 0; attempt < 20; ++attempt) {
        if (!FindVirtualMonitor().found) {
            session_display_owned_ = false;
            detached_topology_saved_ = true;
            TXDR_LOG_INFO("Saved the Windows display topology with MttVDD disconnected.");
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    TXDR_LOG_WARN("MttVDD remained active after saving the detached Windows display topology.");
    return false;
}

} // namespace tetherxdr

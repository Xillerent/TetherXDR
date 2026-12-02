#include "vdd/vdd_manager.h"
#include "core/logger.h"

#include <setupapi.h>
#include <cfgmgr32.h>
#include <algorithm>
#include <cwctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>
#include <chrono>

#pragma comment(lib, "setupapi.lib")

namespace tetherxdr {

static constexpr const wchar_t* kVddPipeName = L"\\\\.\\pipe\\MTTVirtualDisplayPipe";
static constexpr const wchar_t* kVddRegistryPath = L"SOFTWARE\\MikeTheTech\\VirtualDisplayDriver";
static constexpr const wchar_t* kDefaultVddPath = L"C:\\VirtualDisplayDriver";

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
    if (vdd_activated_by_us_ || virtual_mode_changed_by_us_ || vdd_attached_by_us_ || mirror_topology_changed_) {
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
                               OPEN_EXISTING, 0, nullptr);

    if (hPipe == INVALID_HANDLE_VALUE) {
        return false;
    }

    DWORD mode = PIPE_READMODE_MESSAGE;
    SetNamedPipeHandleState(hPipe, &mode, nullptr, nullptr);

    DWORD written = 0;
    DWORD byteLen = static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t));
    BOOL ok = WriteFile(hPipe, cmd.c_str(), byteLen, &written, nullptr);
    ok = ok && written == byteLen;

    if (ok && response != nullptr) {
        char buf[1024]{};
        DWORD readBytes = 0;
        if (ReadFile(hPipe, buf, sizeof(buf) - 1, &readBytes, nullptr)) {
            // The 25.7.23 driver returns PONG as a four-byte ANSI pipe message.
            response->reserve(readBytes);
            for (DWORD i = 0; i < readBytes; ++i) response->push_back(static_cast<unsigned char>(buf[i]));
        } else {
            ok = false;
        }
    }

    CloseHandle(hPipe);
    return ok == TRUE;
}

bool VddManager::PingPipe() const {
    std::wstring resp;
    return SendPipeCommand(L"PING", &resp) && EqualOrdinalInsensitive(resp, L"PONG");
}

bool VddManager::ReadConfiguredMonitorCount(int& monitorCount) const {
    std::wstring vddPath = kDefaultVddPath;
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kVddRegistryPath, 0, KEY_QUERY_VALUE, &key) == ERROR_SUCCESS) {
        wchar_t value[1024]{};
        DWORD bytes = sizeof(value);
        DWORD type = 0;
        if (RegQueryValueExW(key, L"VDDPATH", nullptr, &type, reinterpret_cast<BYTE*>(value), &bytes) == ERROR_SUCCESS &&
            type == REG_SZ && value[0] != L'\0') {
            vddPath = value;
        }
        RegCloseKey(key);
    }

    std::ifstream file(std::filesystem::path(vddPath) / L"vdd_settings.xml", std::ios::binary);
    if (!file) return false;
    std::string xml((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    const size_t open = xml.find("<count>");
    if (open == std::string::npos) return false;
    const size_t valueStart = open + 7;
    const size_t close = xml.find("</count>", valueStart);
    if (close == std::string::npos) return false;

    try {
        size_t consumed = 0;
        const int parsed = std::stoi(xml.substr(valueStart, close - valueStart), &consumed);
        if (parsed < 0 || consumed == 0) return false;
        monitorCount = parsed;
        return true;
    } catch (...) {
        return false;
    }
}

MonitorTargetInfo VddManager::FindVirtualMonitor() const {
    return FindVirtualMonitor(true);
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
    bool savedModeValid = EnumDisplaySettingsW(deviceName.c_str(), ENUM_CURRENT_SETTINGS, &dm) != FALSE;
    if (!savedModeValid) {
        dm = {};
        dm.dmSize = sizeof(dm);
        savedModeValid = EnumDisplaySettingsW(deviceName.c_str(), ENUM_REGISTRY_SETTINGS, &dm) != FALSE;
    }
    if (!virtual_mode_changed_by_us_) {
        if (!savedModeValid && saved_vdd_was_attached_) return false;
        if (saved_vdd_was_attached_) {
            saved_vdd_mode_ = dm;
            saved_vdd_mode_valid_ = savedModeValid;
        }
        if (saved_vdd_device_name_.empty()) saved_vdd_device_name_ = deviceName;
        virtual_mode_changed_by_us_ = true;
    }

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
        applied_vdd_mode_ = dm;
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
    vdd_attached_by_us_ = true;
    saved_vdd_device_name_ = deviceName;
    saved_vdd_was_attached_ = false;
    original_attachment_known_ = true;
    DEVMODEW activeMode{};
    activeMode.dmSize = sizeof(activeMode);
    if (EnumDisplaySettingsW(deviceName.c_str(), ENUM_CURRENT_SETTINGS, &activeMode)) {
        applied_vdd_mode_ = activeMode;
    }
    return true;
}

bool VddManager::DetachVirtualDisplayPath(const std::wstring& deviceName) const {
    std::vector<DISPLAYCONFIG_PATH_INFO> paths;
    std::vector<DISPLAYCONFIG_MODE_INFO> modes;
    if (!CaptureDisplayConfig(paths, modes)) return false;

    std::vector<DISPLAYCONFIG_PATH_INFO> remainingPaths;
    std::vector<DISPLAYCONFIG_MODE_INFO> remainingModes;
    std::vector<UINT32> remap(modes.size(), DISPLAYCONFIG_PATH_MODE_IDX_INVALID);
    bool removedVdd = false;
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
        const bool isVddSource = nameResult == ERROR_SUCCESS && targetResult == ERROR_SUCCESS &&
            EqualOrdinalInsensitive(source.viewGdiDeviceName, deviceName) &&
            (ContainsOrdinalInsensitive(target.monitorFriendlyDeviceName, L"MTT") ||
             ContainsOrdinalInsensitive(target.monitorDevicePath, L"MTT"));
        if (isVddSource) {
            removedVdd = true;
            continue;
        }
        remapMode(path.sourceInfo.modeInfoIdx);
        remapMode(path.targetInfo.modeInfoIdx);
        remainingPaths.push_back(path);
    }

    if (!removedVdd || remainingPaths.empty()) return false;
    const LONG result = SetDisplayConfig(static_cast<UINT32>(remainingPaths.size()), remainingPaths.data(),
        static_cast<UINT32>(remainingModes.size()), remainingModes.data(),
        SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES);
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
    auto existing = FindVirtualMonitor();
    if (!existing.found) {
        if (!IsDriverInstalled()) {
            TXDR_LOG_WARN("The exact MttVDD device is unavailable; refusing primary-display fallback.");
            return false;
        }

        std::wstring instanceId;
        DWORD problemCode = 0;
        if (GetDriverDeviceInfo(instanceId, problemCode) && problemCode != 0) {
            TXDR_LOG_WARN("MttVDD PnP device " + std::string(instanceId.begin(), instanceId.end()) +
                          " has problem code " + std::to_string(problemCode) + "; refusing reload and physical-display fallback.");
            return false;
        }

        if (!ReadConfiguredMonitorCount(original_monitor_count_)) {
            TXDR_LOG_WARN("Cannot read the configured MttVDD display count; refusing activation because its prior setting cannot be restored safely.");
            return false;
        }

        // A positive configured count means an output already exists. Reissuing this
        // command reloads the driver and can crash MttVDD when Windows has detached it.
        if (original_monitor_count_ > 0) {
            existing = FindVirtualMonitor(false);
            if (!existing.found) {
                TXDR_LOG_WARN("MttVDD is configured with an existing output but Windows exposes no target device; refusing SETDISPLAYCOUNT reload and physical-display fallback.");
                original_monitor_count_ = -1;
                return false;
            }
        } else {
            if (!IsPipeWritable()) {
                TXDR_LOG_WARN("The exact MttVDD command pipe is unavailable; refusing primary-display fallback.");
                original_monitor_count_ = -1;
                return false;
            }
            // SETDISPLAYCOUNT also invokes the official driver's RELOAD_DRIVER path.
            if (!SendPipeCommand(L"SETDISPLAYCOUNT 1")) {
                TXDR_LOG_WARN("MttVDD rejected the display-count command before activation.");
                original_monitor_count_ = -1;
                return false;
            }
            vdd_activated_by_us_ = true;
        }

        if (!existing.found) {
            // Wait for the driver to publish the new output only when we created one.
            for (int attempt = 0; attempt < 30; ++attempt) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                existing = FindVirtualMonitor(false);
                if (existing.found) break;
            }
        }
    }

    if (!existing.found) {
        TXDR_LOG_WARN("MttVDD did not publish a virtual output after the display-count request.");
        DeactivateVirtualDisplay();
        outTarget = {};
        return false;
    }

    if (!ApplyDisplayMode(cfg, outTarget)) {
        TXDR_LOG_WARN("MttVDD mode/topology activation failed; reverting changes made by this attempt.");
        DeactivateVirtualDisplay();
        outTarget = {};
        return false;
    }
    return true;
}

bool VddManager::ApplyDisplayMode(const AppConfig& cfg, MonitorTargetInfo& outTarget) {
    auto mon = FindVirtualMonitor(false);
    if (!mon.found) return false;
    if (!original_attachment_known_) {
        saved_vdd_device_name_ = mon.device_name;
        saved_vdd_was_attached_ = FindVirtualMonitor().found;
        original_attachment_known_ = true;
    }

    if (!FindVirtualMonitor().found) {
        if (!AttachVirtualDisplayPath(mon.device_name)) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        mon = FindVirtualMonitor();
        if (!mon.found) return false;
        applied_vdd_mode_ = {};
        applied_vdd_mode_.dmPelsWidth = mon.width;
        applied_vdd_mode_.dmPelsHeight = mon.height;
        applied_vdd_mode_.dmDisplayFrequency = mon.refresh_hz;
        applied_vdd_mode_.dmPosition.x = mon.desktop_rect.left;
        applied_vdd_mode_.dmPosition.y = mon.desktop_rect.top;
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
    return mon.found;
}

bool VddManager::DeactivateVirtualDisplay() {
    bool ok = true;
    if (!RestoreMirrorTopologyIfUnchanged()) ok = false;
    if ((virtual_mode_changed_by_us_ || vdd_attached_by_us_) && !RestoreVirtualDisplayMode()) ok = false;
    if (vdd_activated_by_us_) {
        if (original_monitor_count_ < 0 || !IsPipeWritable() ||
            !SendPipeCommand(L"SETDISPLAYCOUNT " + std::to_wstring(original_monitor_count_))) {
            TXDR_LOG_WARN("Failed to restore the original MttVDD display count.");
            ok = false;
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
    }

    if (ok) {
        TXDR_LOG_INFO("Restored MttVDD settings without overwriting the current Windows display topology.");
        vdd_activated_by_us_ = false;
        original_monitor_count_ = -1;
    }
    return ok;
}

bool VddManager::RestoreVirtualDisplayMode() {
    DEVMODEW current{};
    current.dmSize = sizeof(current);
    if (!EnumDisplaySettingsW(saved_vdd_device_name_.c_str(), ENUM_CURRENT_SETTINGS, &current)) {
        // The device may already have been removed by restoring a driver count of zero.
        virtual_mode_changed_by_us_ = false;
        vdd_attached_by_us_ = false;
        original_attachment_known_ = false;
        saved_vdd_device_name_.clear();
        saved_vdd_mode_valid_ = false;
        return true;
    }
    const bool stillOurMode = current.dmPelsWidth == applied_vdd_mode_.dmPelsWidth &&
        current.dmPelsHeight == applied_vdd_mode_.dmPelsHeight &&
        current.dmDisplayFrequency == applied_vdd_mode_.dmDisplayFrequency &&
        current.dmPosition.x == applied_vdd_mode_.dmPosition.x &&
        current.dmPosition.y == applied_vdd_mode_.dmPosition.y;
    if (stillOurMode) {
        DEVMODEW restore{};
        restore.dmSize = sizeof(restore);
        if (saved_vdd_was_attached_) {
            if (!saved_vdd_mode_valid_) return false;
            restore = saved_vdd_mode_;
            restore.dmSize = sizeof(restore);
        } else {
            // The output was detached before TetherXDR enabled it. Remove only its
            // active CCD path while retaining every currently active non-VDD path.
            const bool detached = DetachVirtualDisplayPath(saved_vdd_device_name_);
            if (detached) {
                virtual_mode_changed_by_us_ = false;
                vdd_attached_by_us_ = false;
                original_attachment_known_ = false;
                saved_vdd_device_name_.clear();
                saved_vdd_was_attached_ = false;
                saved_vdd_mode_valid_ = false;
                return true;
            }
            if (!FindVirtualMonitor().found) {
                // It may already have been detached by a later user change.
                virtual_mode_changed_by_us_ = false;
                vdd_attached_by_us_ = false;
                original_attachment_known_ = false;
                saved_vdd_device_name_.clear();
                saved_vdd_was_attached_ = false;
                saved_vdd_mode_valid_ = false;
                return true;
            }
            TXDR_LOG_WARN("Could not safely restore the previously detached MttVDD output.");
            return false;
        }
        LONG res = ChangeDisplaySettingsExW(saved_vdd_device_name_.c_str(), &restore, nullptr, 0, nullptr);
        if (res != DISP_CHANGE_SUCCESSFUL) {
            TXDR_LOG_WARN("Failed to restore the prior MttVDD attachment/mode: " + std::to_string(res));
            return false;
        }
    } else {
        TXDR_LOG_INFO("MttVDD mode changed after TetherXDR activation; preserving the user's later change.");
    }
    virtual_mode_changed_by_us_ = false;
    vdd_attached_by_us_ = false;
    original_attachment_known_ = false;
    saved_vdd_was_attached_ = false;
    saved_vdd_mode_valid_ = false;
    saved_vdd_device_name_.clear();
    return true;
}

} // namespace tetherxdr

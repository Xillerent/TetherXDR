#include "vdd/vdd_manager.h"
#include "core/logger.h"

#include <setupapi.h>
#include <algorithm>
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
    if (vdd_activated_by_us_ || topology_changed_by_us_) {
        DeactivateVirtualDisplay();
    }
}

bool VddManager::IsDriverInstalled() const {
    return !FindMttVddHardwareIds().empty();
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

bool VddManager::SaveDisplayTopologySnapshot() {
    UINT32 numPaths = 0, numModes = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &numPaths, &numModes) != ERROR_SUCCESS) {
        return false;
    }
    saved_paths_.resize(numPaths);
    saved_modes_.resize(numModes);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &numPaths, saved_paths_.data(),
                           &numModes, saved_modes_.data(), nullptr) != ERROR_SUCCESS) {
        saved_paths_.clear();
        saved_modes_.clear();
        return false;
    }
    if (numPaths == 0) {
        saved_paths_.clear();
        saved_modes_.clear();
        TXDR_LOG_WARN("Cannot safely manage the virtual display because Windows reported no active display paths to snapshot.");
        return false;
    }
    saved_paths_.resize(numPaths);
    saved_modes_.resize(numModes);
    has_snapshot_ = true;
    TXDR_LOG_INFO("Saved Windows display topology snapshot (" + std::to_string(numPaths) + " active paths)");
    return true;
}

bool VddManager::RestoreDisplayTopologySnapshot() {
    if (!has_snapshot_ || saved_paths_.empty()) return false;
    LONG res = SetDisplayConfig(
        static_cast<UINT32>(saved_paths_.size()), saved_paths_.data(),
        static_cast<UINT32>(saved_modes_.size()), saved_modes_.data(),
        SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES | SDC_SAVE_TO_DATABASE);
    if (res == ERROR_SUCCESS) {
        TXDR_LOG_INFO("Restored original Windows display topology snapshot.");
        has_snapshot_ = false;
        saved_paths_.clear();
        saved_modes_.clear();
        return true;
    }
    TXDR_LOG_WARN("SetDisplayConfig restore returned code " + std::to_string(res));
    return false;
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

        if (isVdd && isAttached) {
            DEVMODEW dm{};
            dm.dmSize = sizeof(dm);
            if (EnumDisplaySettingsW(dd.DeviceName, ENUM_CURRENT_SETTINGS, &dm)) {
                info.found = true;
                info.device_name = dd.DeviceName;
                info.friendly_name = drv;
                info.desktop_rect.left = dm.dmPosition.x;
                info.desktop_rect.top = dm.dmPosition.y;
                info.desktop_rect.right = dm.dmPosition.x + static_cast<LONG>(dm.dmPelsWidth);
                info.desktop_rect.bottom = dm.dmPosition.y + static_cast<LONG>(dm.dmPelsHeight);
                info.width = dm.dmPelsWidth;
                info.height = dm.dmPelsHeight;
                info.refresh_hz = dm.dmDisplayFrequency;
                return info;
            }
        }
        dd.cb = sizeof(dd);
    }
    return info;
}

bool VddManager::SetDisplayModeWin32(const std::wstring& deviceName, uint16_t width, uint16_t height, uint16_t hz) const {
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (!EnumDisplaySettingsW(deviceName.c_str(), ENUM_CURRENT_SETTINGS, &dm)) {
        return false;
    }
    dm.dmPelsWidth = width;
    dm.dmPelsHeight = height;
    dm.dmDisplayFrequency = hz;
    dm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;

    // Apply only to the current session. Persisting a mode here would overwrite the user's saved layout.
    LONG res = ChangeDisplaySettingsExW(deviceName.c_str(), &dm, nullptr, 0, nullptr);
    if (res == DISP_CHANGE_SUCCESSFUL) {
        TXDR_LOG_INFO("Applied virtual display mode: " + std::to_string(width) + "x" +
                      std::to_string(height) + "@" + std::to_string(hz) + "Hz");
        return true;
    }
    TXDR_LOG_WARN("ChangeDisplaySettingsExW returned " + std::to_string(res));
    return false;
}

bool VddManager::SetMirrorTopology(bool enableMirror) const {
    UINT32 flags = SDC_APPLY | (enableMirror ? SDC_TOPOLOGY_CLONE : SDC_TOPOLOGY_EXTEND);
    LONG res = SetDisplayConfig(0, nullptr, 0, nullptr, flags);
    return res == ERROR_SUCCESS;
}

bool VddManager::ActivateVirtualDisplay(const AppConfig& cfg, MonitorTargetInfo& outTarget) {
    outTarget = {};
    if (!has_snapshot_ && !SaveDisplayTopologySnapshot()) {
        TXDR_LOG_WARN("Cannot activate the virtual display because the current topology could not be snapshotted.");
        return false;
    }

    auto existing = FindVirtualMonitor();
    if (!existing.found) {
        if (!IsDriverInstalled() || !IsPipeWritable()) {
            TXDR_LOG_WARN("The exact MttVDD device or its command pipe is unavailable; refusing primary-display fallback.");
            has_snapshot_ = false;
            saved_paths_.clear();
            saved_modes_.clear();
            return false;
        }

        if (!ReadConfiguredMonitorCount(original_monitor_count_)) {
            TXDR_LOG_WARN("Cannot read the configured MttVDD display count; refusing activation because its prior setting cannot be restored safely.");
            has_snapshot_ = false;
            saved_paths_.clear();
            saved_modes_.clear();
            return false;
        }

        // SETDISPLAYCOUNT also invokes the official driver's RELOAD_DRIVER path.
        if (!SendPipeCommand(L"SETDISPLAYCOUNT 1")) {
            TXDR_LOG_WARN("MttVDD rejected the display-count command before activation.");
            original_monitor_count_ = -1;
            has_snapshot_ = false;
            saved_paths_.clear();
            saved_modes_.clear();
            return false;
        }
        vdd_activated_by_us_ = true;

        // Wait up to 3 seconds for Windows to attach the virtual display
        for (int attempt = 0; attempt < 30; ++attempt) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            existing = FindVirtualMonitor();
            if (existing.found) break;
        }
    }

    if (!existing.found) {
        TXDR_LOG_WARN("MttVDD did not publish an active virtual output after the display-count request.");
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
    if (!SetMirrorTopology(cfg.mirror_mode)) {
        TXDR_LOG_WARN("SetDisplayConfig could not apply the requested MttVDD topology.");
        return false;
    }
    topology_changed_by_us_ = true;

    auto mon = FindVirtualMonitor();
    if (!mon.found) return false;

    if (!cfg.mirror_mode && (mon.width != cfg.width || mon.height != cfg.height || mon.refresh_hz != cfg.refresh_hz)) {
        if (!SetDisplayModeWin32(mon.device_name, cfg.width, cfg.height, cfg.refresh_hz)) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        mon = FindVirtualMonitor();
        if (!mon.found || mon.width != cfg.width || mon.height != cfg.height || mon.refresh_hz != cfg.refresh_hz) {
            TXDR_LOG_WARN("Windows did not switch the MttVDD output to the requested dimensions and refresh rate.");
            return false;
        }
    }
    outTarget = mon;
    return mon.found;
}

bool VddManager::DeactivateVirtualDisplay() {
    bool ok = true;
    if (vdd_activated_by_us_) {
        if (original_monitor_count_ < 0 || !IsPipeWritable() ||
            !SendPipeCommand(L"SETDISPLAYCOUNT " + std::to_wstring(original_monitor_count_))) {
            TXDR_LOG_WARN("Failed to restore the original MttVDD display count.");
            ok = false;
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
    }

    if (has_snapshot_) {
        if (!RestoreDisplayTopologySnapshot()) ok = false;
    }

    if (ok) {
        TXDR_LOG_INFO("Restored MttVDD settings and original Windows display topology.");
        vdd_activated_by_us_ = false;
        topology_changed_by_us_ = false;
        original_monitor_count_ = -1;
    }
    return ok;
}

} // namespace tetherxdr

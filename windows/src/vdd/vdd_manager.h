#pragma once

#include <windows.h>
#include <string>
#include <vector>
#include "core/config.h"

namespace tetherxdr {

struct MonitorTargetInfo {
    bool found = false;
    std::wstring device_name;   // e.g. \\.\DISPLAY4
    std::wstring friendly_name;
    RECT desktop_rect{};
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t refresh_hz = 0;
};

class VddManager {
public:
    VddManager() = default;
    ~VddManager();

    bool IsDriverInstalled() const;
    // True if the exact MttVDD named pipe accepted a harmless PING write. This does not imply a reply.
    bool IsPipeWritable() const;
    bool PingPipe() const;

    // Captures current active monitor topology before adding virtual display
    bool SaveDisplayTopologySnapshot();
    bool RestoreDisplayTopologySnapshot();

    // Activates only the MttVDD output, preserving existing driver configuration and restoring prior state on shutdown.
    bool ActivateVirtualDisplay(const AppConfig& cfg, MonitorTargetInfo& outTarget);
    bool DeactivateVirtualDisplay();

    // Updates the current-session mode and topology (resolution, Hz, Extend/Mirror).
    bool ApplyDisplayMode(const AppConfig& cfg, MonitorTargetInfo& outTarget);

    // Locates the active MttVDD virtual display output
    MonitorTargetInfo FindVirtualMonitor() const;

private:
    bool SendPipeCommand(const std::wstring& cmd, std::wstring* response = nullptr) const;
    bool ReadConfiguredMonitorCount(int& monitorCount) const;
    bool SetDisplayModeWin32(const std::wstring& deviceName, uint16_t width, uint16_t height, uint16_t hz) const;
    bool SetMirrorTopology(bool enableMirror) const;

    bool has_snapshot_ = false;
    std::vector<DISPLAYCONFIG_PATH_INFO> saved_paths_;
    std::vector<DISPLAYCONFIG_MODE_INFO> saved_modes_;
    bool vdd_activated_by_us_ = false;
    bool topology_changed_by_us_ = false;
    int original_monitor_count_ = -1;
};

} // namespace tetherxdr

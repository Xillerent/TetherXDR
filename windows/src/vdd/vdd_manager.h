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
    // Returns the present Root\\MttVDD device's PnP instance ID and CM problem code.
    bool GetDriverDeviceInfo(std::wstring& instanceId, DWORD& problemCode) const;
    // True if the exact MttVDD named pipe accepted a harmless PING write. This does not imply a reply.
    bool IsPipeWritable() const;
    bool PingPipe() const;

    // Activates only the MttVDD output, preserving other displays and restoring its prior mode on shutdown.
    bool ActivateVirtualDisplay(const AppConfig& cfg, MonitorTargetInfo& outTarget);
    bool DeactivateVirtualDisplay();

    // Updates the current-session mode and topology (resolution, Hz, Extend/Mirror).
    bool ApplyDisplayMode(const AppConfig& cfg, MonitorTargetInfo& outTarget);

    // Locates the active MttVDD virtual display output
    MonitorTargetInfo FindVirtualMonitor() const;

private:
    bool SendPipeCommand(const std::wstring& cmd, std::wstring* response = nullptr) const;
    bool ReadConfiguredMonitorCount(int& monitorCount) const;
    bool SetDisplayModeWin32(const std::wstring& deviceName, uint16_t width, uint16_t height, uint16_t hz);
    bool SetMirrorTopology();
    bool CaptureDisplayConfig(std::vector<DISPLAYCONFIG_PATH_INFO>& paths,
                              std::vector<DISPLAYCONFIG_MODE_INFO>& modes) const;
    bool AttachVirtualDisplayPath(const std::wstring& deviceName);
    bool DetachVirtualDisplayPath(const std::wstring& deviceName) const;
    bool RestoreMirrorTopologyIfUnchanged();
    MonitorTargetInfo FindVirtualMonitor(bool requireAttached) const;
    bool RestoreVirtualDisplayMode();

    bool virtual_mode_changed_by_us_ = false;
    bool vdd_attached_by_us_ = false;
    bool original_attachment_known_ = false;
    bool saved_vdd_was_attached_ = false;
    bool saved_vdd_mode_valid_ = false;
    std::wstring saved_vdd_device_name_;
    DEVMODEW saved_vdd_mode_{};
    DEVMODEW applied_vdd_mode_{};
    std::vector<DISPLAYCONFIG_PATH_INFO> mirror_original_paths_;
    std::vector<DISPLAYCONFIG_MODE_INFO> mirror_original_modes_;
    std::vector<DISPLAYCONFIG_PATH_INFO> mirror_applied_paths_;
    std::vector<DISPLAYCONFIG_MODE_INFO> mirror_applied_modes_;
    bool mirror_topology_changed_ = false;
    bool vdd_activated_by_us_ = false;
    int original_monitor_count_ = -1;
};

} // namespace tetherxdr

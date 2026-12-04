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

    // Attach MttVDD temporarily for a negotiated session and persist its idle detachment.
    bool ActivateVirtualDisplay(const AppConfig& cfg, MonitorTargetInfo& outTarget);
    bool DeactivateVirtualDisplay();
    bool EnsureVirtualDisplayDetached(bool requireTarget = false);

    // Locates the active MttVDD virtual display output
    MonitorTargetInfo FindVirtualMonitor() const;
    // Reads only current physical desktop bounds for a cached GDI name; no PnP or mode enumeration.
    bool RefreshVirtualMonitorRect(const std::wstring& deviceName, RECT& outRect) const;

    // Applies a position to the MttVDD output only. Remember coordinates are supplied/stored by
    // the caller so the preference can live in the app's per-user settings. No physical display
    // is moved. Positions that would overlap an attached display (including a mirror) are rejected.
    bool ApplyVirtualDisplayPlacement(VirtualDisplayPlacement placement,
                                      const std::wstring& deviceName,
                                      const POINT* rememberedPosition = nullptr,
                                      POINT* appliedPosition = nullptr);

private:
    bool SendPipeCommand(const std::wstring& cmd, std::wstring* response = nullptr) const;
    bool SetDisplayModeWin32(const std::wstring& deviceName, uint16_t width, uint16_t height, uint16_t hz);
    bool SetMirrorTopology();
    bool CaptureDisplayConfig(std::vector<DISPLAYCONFIG_PATH_INFO>& paths,
                              std::vector<DISPLAYCONFIG_MODE_INFO>& modes) const;
    bool AttachVirtualDisplayPath(const std::wstring& deviceName);
    bool SaveDetachedTopology(const std::wstring& deviceName) const;
    bool RestoreMirrorTopologyIfUnchanged();
    MonitorTargetInfo FindVirtualMonitor(bool requireAttached) const;
    bool ApplyDisplayMode(const AppConfig& cfg, MonitorTargetInfo& outTarget);

    bool session_display_owned_ = false;
    bool detached_topology_saved_ = false;
    std::vector<DISPLAYCONFIG_PATH_INFO> mirror_original_paths_;
    std::vector<DISPLAYCONFIG_MODE_INFO> mirror_original_modes_;
    std::vector<DISPLAYCONFIG_PATH_INFO> mirror_applied_paths_;
    std::vector<DISPLAYCONFIG_MODE_INFO> mirror_applied_modes_;
    bool mirror_topology_changed_ = false;
};

} // namespace tetherxdr

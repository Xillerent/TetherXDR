#pragma once

#include "core/config.h"

namespace tetherxdr {

// Per-Windows-user settings, committed together in one user-scoped DPAPI value.
void LoadWebRtcSettings(WebRtcConfig& config, const wchar_t* registryPath = nullptr);
bool SaveWebRtcSettings(const WebRtcConfig& config, const wchar_t* registryPath = nullptr);

} // namespace tetherxdr

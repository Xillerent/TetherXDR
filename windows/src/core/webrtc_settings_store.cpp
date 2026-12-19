#include "core/webrtc_settings_store.h"

#include <windows.h>
#include <wincrypt.h>

#include <iomanip>
#include <sstream>
#include <vector>

namespace tetherxdr {
namespace {

constexpr wchar_t kSettingsKey[] = L"Software\\TetherXDR";
constexpr wchar_t kSettingsValue[] = L"WebRtcSettingsV1";
constexpr DWORD kMaxSettingsBytes = 65536;

} // namespace

void LoadWebRtcSettings(WebRtcConfig& config, const wchar_t* registryPath) {
    DWORD bytes = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, registryPath ? registryPath : kSettingsKey,
                     kSettingsValue, RRF_RT_REG_BINARY, nullptr, nullptr, &bytes) != ERROR_SUCCESS ||
        bytes == 0 || bytes > kMaxSettingsBytes) return;
    std::vector<BYTE> encrypted(bytes);
    if (RegGetValueW(HKEY_CURRENT_USER, registryPath ? registryPath : kSettingsKey,
                     kSettingsValue, RRF_RT_REG_BINARY, nullptr, encrypted.data(), &bytes) != ERROR_SUCCESS) return;
    DATA_BLOB input{bytes, encrypted.data()};
    DATA_BLOB output{};
    if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output)) return;
    std::istringstream data(std::string(reinterpret_cast<const char*>(output.pbData), output.cbData));
    SecureZeroMemory(output.pbData, output.cbData);
    LocalFree(output.pbData);

    WebRtcConfig restored;
    if (data >> std::quoted(restored.signaling_url) >> std::quoted(restored.stun_url) >>
        std::quoted(restored.turn_url) >> std::quoted(restored.turn_user) >>
        std::quoted(restored.turn_password) >> std::quoted(restored.bind_ipv4) >> restored.relay_only) {
        // Older builds listed link-local addresses from disconnected adapters.
        // Ignore that unusable Internet binding without rewriting saved settings.
        if (restored.bind_ipv4.starts_with("169.254.") || restored.bind_ipv4.starts_with("127."))
            restored.bind_ipv4.clear();
        if ((data >> std::ws).eof()) config = std::move(restored);
    }
}

bool SaveWebRtcSettings(const WebRtcConfig& config, const wchar_t* registryPath) {
    std::ostringstream data;
    data << std::quoted(config.signaling_url) << ' ' << std::quoted(config.stun_url) << ' ' <<
        std::quoted(config.turn_url) << ' ' << std::quoted(config.turn_user) << ' ' <<
        std::quoted(config.turn_password) << ' ' << std::quoted(config.bind_ipv4) << ' ' << config.relay_only;
    auto serialized = std::move(data).str();
    DATA_BLOB input{static_cast<DWORD>(serialized.size()), reinterpret_cast<BYTE*>(serialized.data())};
    DATA_BLOB output{};
    const bool protectedData = CryptProtectData(&input, L"TetherXDR WebRTC settings", nullptr, nullptr, nullptr,
                                                CRYPTPROTECT_UI_FORBIDDEN, &output) != FALSE;
    SecureZeroMemory(serialized.data(), serialized.size());
    if (!protectedData) return false;
    // One registry update commits the complete configuration.
    HKEY key = nullptr;
    const bool saved = output.cbData <= kMaxSettingsBytes &&
        RegCreateKeyExW(HKEY_CURRENT_USER, registryPath ? registryPath : kSettingsKey, 0, nullptr, 0,
                        KEY_SET_VALUE, nullptr, &key, nullptr) == ERROR_SUCCESS &&
        RegSetValueExW(key, kSettingsValue, 0, REG_BINARY, output.pbData, output.cbData) == ERROR_SUCCESS;
    if (key) RegCloseKey(key);
    LocalFree(output.pbData);
    return saved;
}

} // namespace tetherxdr

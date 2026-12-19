#include "core/webrtc_settings_store.h"

#include <windows.h>

#include <iostream>
#include <string>

using namespace tetherxdr;

int main() {
    constexpr wchar_t key[] = L"Software\\TetherXDR\\WebRtcPersistenceSmoke";
    RegDeleteTreeW(HKEY_CURRENT_USER, key);

    WebRtcConfig applied;
    applied.signaling_url = "https://signal.example.test/room";
    applied.stun_url = "stun:stun.example.test:3478";
    applied.turn_url = "turn:relay.example.test:3478";
    applied.turn_user = "test-user-credential";
    applied.turn_password = "test-password-credential";
    applied.bind_ipv4 = "192.0.2.42";
    applied.relay_only = true;
    if (!SaveWebRtcSettings(applied, key)) return 1;

    // A fresh object models a process restart and forces a disk/registry reload.
    WebRtcConfig restored;
    LoadWebRtcSettings(restored, key);
    if (restored != applied) return 2;

    HKEY settings = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, key, 0, KEY_QUERY_VALUE, &settings) != ERROR_SUCCESS) return 3;
    DWORD bytes = 0;
    LONG readRc = RegQueryValueExW(settings, L"WebRtcSettingsV1", nullptr, nullptr, nullptr, &bytes);
    std::string stored;
    if (readRc == ERROR_SUCCESS && bytes <= 65536) {
        stored.resize(bytes);
        readRc = RegQueryValueExW(settings, L"WebRtcSettingsV1", nullptr, nullptr,
                                  reinterpret_cast<BYTE*>(stored.data()), &bytes);
    }
    RegCloseKey(settings);
    const bool containsPlaintext = readRc == ERROR_SUCCESS &&
        (stored.find(applied.turn_user) != std::string::npos ||
         stored.find(applied.turn_password) != std::string::npos);
    if (readRc != ERROR_SUCCESS || containsPlaintext) {
        std::cerr << "Credential storage inspection failed (registry status " << readRc << ", bytes " << bytes << ").\n";
        return 4;
    }

    auto offline = applied;
    offline.bind_ipv4 = "169.254.1.2";
    if (!SaveWebRtcSettings(offline, key)) return 7;
    WebRtcConfig recovered;
    LoadWebRtcSettings(recovered, key);
    offline.bind_ipv4.clear();
    if (recovered != offline) return 8;
    if (!SaveWebRtcSettings(WebRtcConfig{}, key)) return 5;
    WebRtcConfig cleared = applied;
    LoadWebRtcSettings(cleared, key);
    if (cleared != WebRtcConfig{}) return 6;
    RegDeleteTreeW(HKEY_CURRENT_USER, key);
    std::cout << "WebRTC settings restore, DPAPI credential storage, and clear passed.\n";
    return 0;
}

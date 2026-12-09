#include "ui/webview_window.h"
#include "core/webrtc_settings_store.h"
#include "core/logger.h"

#include <dwmapi.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <wrl/event.h>
#include <wtsapi32.h>
#include <wincred.h>
#include <iphlpapi.h>
#include <ws2tcpip.h>
#include <charconv>
#include <sstream>
#include <iomanip>
#include <regex>
#include <vector>

#pragma comment(lib, "wtsapi32.lib")

namespace tetherxdr {

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

static constexpr UINT_PTR kTimerTelemetryId = 1001;
static constexpr auto kWirelessCredential = L"TetherXDR Wireless Pairing";

static std::string GetWirelessPairingKey(bool rotate) {
    PCREDENTIALW credential = nullptr;
    if (!rotate && CredReadW(kWirelessCredential, CRED_TYPE_GENERIC, 0, &credential)) {
        std::string key;
        if (credential->CredentialBlobSize == 64)
            key.assign(reinterpret_cast<const char*>(credential->CredentialBlob), credential->CredentialBlobSize);
        CredFree(credential);
        if (WirelessCrypto::IsPairingKey(key)) return key;
    }
    auto key = WirelessCrypto::GeneratePairingKey();
    if (key.empty()) return {};
    CREDENTIALW entry{};
    entry.Type = CRED_TYPE_GENERIC;
    entry.TargetName = const_cast<wchar_t*>(kWirelessCredential);
    entry.CredentialBlobSize = static_cast<DWORD>(key.size());
    entry.CredentialBlob = reinterpret_cast<LPBYTE>(key.data());
    entry.Persist = CRED_PERSIST_LOCAL_MACHINE;
    return CredWriteW(&entry, 0) ? key : std::string{};
}

static std::string EscapeJson(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': break;
        case '\t': out += "  "; break;
        default:
            if (static_cast<unsigned char>(c) >= 0x20) out += c;
            break;
        }
    }
    return out;
}

static std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

static std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

static std::string WebRtcIpv4InterfacesJson() {
    ULONG bytes = 16 * 1024;
    std::vector<unsigned char> buffer(bytes);
    ULONG status = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                        nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()), &bytes);
    if (status == ERROR_BUFFER_OVERFLOW) {
        buffer.resize(bytes);
        status = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                      nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()), &bytes);
    }
    std::ostringstream out;
    out << "[";
    bool first = true;
    if (status == NO_ERROR) {
        for (auto* adapter = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()); adapter; adapter = adapter->Next) {
            if (adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
            std::string name = EscapeJson(WideToUtf8(adapter->FriendlyName ? adapter->FriendlyName : L"Network adapter"));
            for (auto* address = adapter->FirstUnicastAddress; address; address = address->Next) {
                if (!address->Address.lpSockaddr || address->Address.lpSockaddr->sa_family != AF_INET) continue;
                auto* ipv4 = reinterpret_cast<sockaddr_in*>(address->Address.lpSockaddr);
                char ip[INET_ADDRSTRLEN]{};
                if (!InetNtopA(AF_INET, &ipv4->sin_addr, ip, sizeof(ip))) continue;
                if (!first) out << ",";
                first = false;
                out << "{\"name\":\"" << name << "\",\"ip\":\"" << ip << "\",\"index\":" << adapter->IfIndex
                    << ",\"up\":" << (adapter->OperStatus == IfOperStatusUp ? "true" : "false") << "}";
            }
        }
    }
    out << "]";
    return out.str();
}

WebViewWindow::WebViewWindow(HINSTANCE hInst, TetherEngine& engine)
    : hinst_(hInst), engine_(engine) {}

WebViewWindow::~WebViewWindow() {
    if (hwnd_) {
        WTSUnRegisterSessionNotification(hwnd_);
    }
}

bool WebViewWindow::CreateAndShow() {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WebViewWindow::WndProc;
    wc.hInstance = hinst_;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    wc.lpszClassName = L"TetherXDRMainWindow";
    RegisterClassExW(&wc);

    hwnd_ = CreateWindowExW(
        0,
        wc.lpszClassName,
        L"TetherXDR",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT,
        1060, 780,
        nullptr, nullptr, hinst_, this);

    if (!hwnd_) return false;

    const BOOL darkMode = FALSE;
    DwmSetWindowAttribute(hwnd_, DWMWA_USE_IMMERSIVE_DARK_MODE, &darkMode, sizeof(darkMode));
    const auto backdrop = DWMSBT_TRANSIENTWINDOW;
    const MARGINS glass{-1, -1, -1, -1};
    acrylic_available_ =
        SUCCEEDED(DwmSetWindowAttribute(hwnd_, DWMWA_SYSTEMBACKDROP_TYPE, &backdrop, sizeof(backdrop))) &&
        SUCCEEDED(DwmExtendFrameIntoClientArea(hwnd_, &glass));

    // Register lock/unlock & sleep/wake notifications for OLED burn-in care & auto-reconnect
    WTSRegisterSessionNotification(hwnd_, NOTIFY_FOR_THIS_SESSION);

    ShowWindow(hwnd_, SW_SHOW);
    UpdateWindow(hwnd_);

    InitWebView();
    SetTimer(hwnd_, kTimerTelemetryId, 500, nullptr);
    return true;
}

int WebViewWindow::RunMessageLoop() {
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

LRESULT CALLBACK WebViewWindow::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    WebViewWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = reinterpret_cast<WebViewWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<WebViewWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) {
        return self->HandleMessage(hwnd, msg, wp, lp);
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT WebViewWindow::HandleMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_GETMINMAXINFO: {
        auto* bounds = reinterpret_cast<MINMAXINFO*>(lp);
        const UINT dpi = GetDpiForWindow(hwnd);
        if (dpi != 0) {
            bounds->ptMinTrackSize.x = MulDiv(600, dpi, USER_DEFAULT_SCREEN_DPI);
            bounds->ptMinTrackSize.y = MulDiv(470, dpi, USER_DEFAULT_SCREEN_DPI);
        }
        return 0;
    }
    case WM_SIZE:
        ResizeWebView();
        return 0;
    case WM_DISPLAYCHANGE:
        engine_.NotifyDisplayTopologyChanged();
        break;
    case WM_TIMER:
        if (wp == kTimerTelemetryId) {
            PushTelemetryToUi();
        }
        return 0;
    case WM_POWERBROADCAST:
        if (wp == PBT_APMSUSPEND) {
            engine_.NotifyPowerEvent(true);
        } else if (wp == PBT_APMRESUMEAUTOMATIC || wp == PBT_APMRESUMESUSPEND) {
            engine_.NotifyPowerEvent(false);
        }
        return TRUE;
    case WM_WTSSESSION_CHANGE:
        if (wp == WTS_SESSION_LOCK) {
            engine_.NotifyPowerEvent(true);
        } else if (wp == WTS_SESSION_UNLOCK) {
            engine_.NotifyPowerEvent(false);
        }
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, kTimerTelemetryId);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void WebViewWindow::ResizeWebView() {
    if (!controller_ || !hwnd_) return;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    controller_->put_Bounds(rc);
}

void WebViewWindow::InitWebView() {
    wchar_t exePath[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    PathRemoveFileSpecW(exePath);
    std::wstring userDataDir = std::wstring(exePath) + L"\\webview2_data";
    std::wstring uiIndex = std::wstring(exePath) + L"\\ui\\index.html";

    CreateCoreWebView2EnvironmentWithOptions(
        nullptr,
        userDataDir.c_str(),
        nullptr,
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [this, uiIndex](HRESULT hr, ICoreWebView2Environment* env) -> HRESULT {
                if (FAILED(hr) || !env) {
                    TXDR_LOG_ERR("WebView2 environment creation failed hr=" + std::to_string(hr));
                    return hr;
                }
                env->CreateCoreWebView2Controller(
                    hwnd_,
                    Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                        [this, uiIndex](HRESULT hr2, ICoreWebView2Controller* ctrl) -> HRESULT {
                            if (FAILED(hr2) || !ctrl) return hr2;
                            controller_ = ctrl;
                            if (acrylic_available_) {
                                ComPtr<ICoreWebView2Controller2> transparent;
                                acrylic_available_ = SUCCEEDED(controller_.As(&transparent)) &&
                                    SUCCEEDED(transparent->put_DefaultBackgroundColor({0, 0, 0, 0}));
                            }
                            controller_->get_CoreWebView2(&webview_);
                            ResizeWebView();

                            if (webview_) {
                                webview_->add_WebMessageReceived(
                                    Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                                        [this](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                                            LPWSTR msgRaw = nullptr;
                                            if (SUCCEEDED(args->TryGetWebMessageAsString(&msgRaw)) && msgRaw) {
                                                HandleWebMessage(msgRaw);
                                                CoTaskMemFree(msgRaw);
                                            }
                                            return S_OK;
                                        }).Get(),
                                    nullptr);

                                std::wstring fileUrl = L"file:///" + uiIndex;
                                for (auto& ch : fileUrl) {
                                    if (ch == L'\\') ch = L'/';
                                }
                                webview_->Navigate(fileUrl.c_str());
                            }
                            return S_OK;
                        }).Get());
                return S_OK;
            }).Get());
}

void WebViewWindow::HandleWebMessage(const std::wstring& jsonW) {
    std::string json = WideToUtf8(jsonW);

    auto getStr = [&](const std::string& key) -> std::string {
        std::regex re("\"" + key + "\"\\s*:\\s*\"([^\"]*)\"");
        std::smatch m;
        return std::regex_search(json, m, re) ? m[1].str() : "";
    };
    auto getInt = [&](const std::string& key, int defVal) -> int {
        std::regex re("\"" + key + "\"\\s*:\\s*(-?\\d+)");
        std::smatch m;
        if (!std::regex_search(json, m, re)) return defVal;
        auto digits = m[1].str();
        int value = 0;
        const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), value);
        return parsed.ec == std::errc{} ? value : defVal;
    };
    auto getBool = [&](const std::string& key, bool defVal) -> bool {
        std::regex re("\"" + key + "\"\\s*:\\s*(true|false)");
        std::smatch m;
        return std::regex_search(json, m, re) ? (m[1].str() == "true") : defVal;
    };

    std::string cmd = getStr("cmd");
    if (cmd == "update_config") {
        AppConfig cfg = engine_.GetConfig();
        cfg.width = static_cast<uint16_t>(getInt("width", cfg.width));
        cfg.height = static_cast<uint16_t>(getInt("height", cfg.height));
        cfg.refresh_hz = static_cast<uint16_t>(getInt("refresh_hz", cfg.refresh_hz));
        cfg.chroma_mode = static_cast<ChromaMode>(getInt("chroma_mode", static_cast<int>(cfg.chroma_mode)));
        cfg.color_space = static_cast<ColorSpace>(getInt("color_space", static_cast<int>(cfg.color_space)));
        cfg.bitrate_mbps = static_cast<uint32_t>(getInt("bitrate_mbps", static_cast<int>(cfg.bitrate_mbps)));
        cfg.mirror_mode = getBool("mirror_mode", cfg.mirror_mode);
        cfg.transport_mode = static_cast<TransportMode>(getInt("transport_mode", static_cast<int>(cfg.transport_mode)));
        cfg.wired_nic_ip = getStr("wired_nic_ip");
        cfg.pen_input_enabled = getBool("pen_input_enabled", cfg.pen_input_enabled);
        cfg.touch_input_enabled = cfg.pen_input_enabled;
        cfg.oled_protect = getBool("oled_protect", cfg.oled_protect);
        std::string lang = getStr("language");
        if (!lang.empty()) cfg.language = lang;
        engine_.UpdateConfig(cfg);
    } else if (cmd == "get_audio_preference" || cmd == "set_audio_preference") {
        auto cfg = engine_.GetConfig();
        if (cmd == "set_audio_preference") {
            cfg.audio_enabled = getBool("enabled", cfg.audio_enabled);
            engine_.UpdateConfig(cfg);
        }
        if (webview_) webview_->ExecuteScript(cfg.audio_enabled ? L"window.setAudioPreference(true);"
                                                               : L"window.setAudioPreference(false);", nullptr);
    } else if (cmd == "get_window_appearance") {
        if (webview_) {
            webview_->ExecuteScript(acrylic_available_ ? L"window.setAcrylicAvailable(true);"
                                                     : L"window.setAcrylicAvailable(false);", nullptr);
        }
    } else if (cmd == "get_wired_port_settings" || cmd == "set_wired_port_settings") {
        auto cfg = engine_.GetConfig();
        if (cmd == "set_wired_port_settings") {
            const int port = getInt("wired_preferred_port", 0);
            if (port >= 1 && port <= 65535) {
                cfg.wired_preferred_port = static_cast<uint16_t>(port);
                cfg.wired_auto_port = getBool("wired_auto_port", cfg.wired_auto_port);
                engine_.UpdateConfig(cfg, true);
            }
            cfg = engine_.GetConfig();
        }
        if (webview_) {
            const auto script = L"window.setWiredPortSettings(" + std::to_wstring(cfg.wired_preferred_port) +
                (cfg.wired_auto_port ? L",true);" : L",false);");
            webview_->ExecuteScript(script.c_str(), nullptr);
        }
    } else if (cmd == "get_display_placement") {
        const auto mode = static_cast<unsigned>(engine_.GetConfig().display_placement);
        if (webview_) webview_->ExecuteScript((L"window.setDisplayPlacement(" + std::to_wstring(mode) + L");").c_str(), nullptr);
    } else if (cmd == "update_display_placement") {
        const int mode = getInt("mode", -1);
        if (mode >= 0 && mode <= static_cast<int>(VirtualDisplayPlacement::LeftOfPrimary)) {
            auto cfg = engine_.GetConfig();
            cfg.display_placement = static_cast<VirtualDisplayPlacement>(mode);
            engine_.UpdateConfig(cfg);
        }
    } else if (cmd == "get_webrtc_support") {
        if (webview_) {
#ifdef TETHERXDR_ENABLE_WEBRTC
            const auto saved = engine_.GetConfig().webrtc;
            auto script = "window.setWebRtcSupported(true);window.setWebRtcInterfaces(" + WebRtcIpv4InterfacesJson() +
                ",\"" + EscapeJson(saved.bind_ipv4) + "\");window.setWebRtcSettings({signaling:\"" +
                EscapeJson(saved.signaling_url) + "\",stun:\"" + EscapeJson(saved.stun_url) + "\",turn:\"" +
                EscapeJson(saved.turn_url) + "\",turn_user:\"" + EscapeJson(saved.turn_user) + "\",turn_password:\"" +
                EscapeJson(saved.turn_password) + "\",relay_only:" + (saved.relay_only ? "true" : "false") + "});";
            webview_->ExecuteScript(Utf8ToWide(script).c_str(), nullptr);
#else
            webview_->ExecuteScript(L"window.setWebRtcSupported(false);", nullptr);
#endif
        }
#ifdef TETHERXDR_ENABLE_WEBRTC
    } else if (cmd == "update_webrtc") {
        auto cfg = engine_.GetConfig();
        WebRtcConfig remote;
        remote.signaling_url = getStr("signaling");
        remote.stun_url = getStr("stun");
        remote.turn_url = getStr("turn");
        remote.bind_ipv4 = getStr("bind_ipv4");
        auto decodeCredential = [&](const char* field) {
            auto value = getStr(field);
            if (!value.empty() && SUCCEEDED(UrlUnescapeA(value.data(), nullptr, nullptr, URL_UNESCAPE_INPLACE))) {
                value.resize(std::char_traits<char>::length(value.c_str()));
            }
            return value;
        };
        remote.turn_user = decodeCredential("turn_user");
        remote.turn_password = decodeCredential("turn_password");
        remote.relay_only = getBool("relay_only", false);
        const wchar_t* error = L"";
        if (!WebRtcHost::ValidConfig(remote)) {
            error = L"config";
        } else if (!SaveWebRtcSettings(remote)) {
            error = L"storage";
        } else {
            if (!remote.signaling_url.empty() && cfg.wireless_pairing_key.empty()) error = L"pairing";
            cfg.webrtc = std::move(remote);
            engine_.UpdateConfig(cfg);
        }
        if (webview_) webview_->ExecuteScript((std::wstring(L"window.webRtcConfigured('") + error + L"');").c_str(), nullptr);
#endif
    } else if (cmd == "update_wireless") {
        auto cfg = engine_.GetConfig();
        const auto relay = getStr("relay");
        const bool enabled = getBool("enabled", false);
        std::wstring error;
        if (!IsWirelessRelayAddress(relay)) {
            error = L"address";
        } else if (enabled && cfg.wireless_pairing_key.empty()) {
            cfg.wireless_pairing_key = GetWirelessPairingKey(false);
            if (cfg.wireless_pairing_key.empty()) error = L"key";
        } else if (!enabled) {
            cfg.wireless_pairing_key.clear();
        }
        if (error.empty()) {
            cfg.wireless_relay = enabled ? relay : std::string{};
            engine_.UpdateConfig(cfg);
        }
        std::string hostList;
        for (const auto& address : WirelessHostAddresses()) {
            if (!hostList.empty()) hostList += ", ";
            hostList += address;
        }
        const auto addresses = Utf8ToWide(hostList);
        if (webview_) webview_->ExecuteScript((L"window.wirelessConfigured(\"" + error + L"\",\"" + addresses + L"\");").c_str(), nullptr);
    } else if (cmd == "show_wireless_key" || cmd == "rotate_wireless_key") {
        auto cfg = engine_.GetConfig();
        if (!cfg.wireless_pairing_key.empty() && cmd == "rotate_wireless_key") {
            auto replacement = GetWirelessPairingKey(true);
            if (!replacement.empty()) {
                cfg.wireless_pairing_key = std::move(replacement);
                engine_.UpdateConfig(cfg);
            } else {
                if (webview_) webview_->ExecuteScript(L"window.wirelessConfigured(\"key\",\"\");", nullptr);
                return;
            }
        }
        if (webview_ && !cfg.wireless_pairing_key.empty()) {
            const auto code = Utf8ToWide(cfg.wireless_pairing_key);
            webview_->ExecuteScript((L"window.showWirelessKey(\"" + code + L"\");").c_str(), nullptr);
        }
    } else if (cmd == "reconnect") {
        engine_.ForceReconnect();
    } else if (cmd == "repair_vdd") {
        std::wstring instance;
        DWORD problem = 0;
        VddManager monitor;
        if (monitor.GetDriverDeviceInfo(instance, problem) && problem != 0 && problem != MAXDWORD) {
            wchar_t system[MAX_PATH]{};
            if (GetSystemDirectoryW(system, MAX_PATH)) {
                const std::wstring utility = std::wstring(system) + L"\\pnputil.exe";
                const std::wstring args = L"/restart-device \"" + instance + L"\"";
                const auto rc = reinterpret_cast<INT_PTR>(ShellExecuteW(hwnd_, L"runas", utility.c_str(), args.c_str(), nullptr, SW_HIDE));
                if (rc <= 32) TXDR_LOG_WARN("Windows did not start the MttVDD repair.");
            }
        }
    } else if (cmd == "install_vdd") {
        wchar_t directory[MAX_PATH]{};
        GetModuleFileNameW(nullptr, directory, MAX_PATH);
        PathRemoveFileSpecW(directory);
        std::wstring script = std::wstring(directory) + L"\\vdd\\install_vdd.ps1";
        std::wstring args = L"-NoProfile -ExecutionPolicy RemoteSigned -File \"" + script + L"\"";
        ShellExecuteW(hwnd_, L"runas", L"powershell.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
    } else if (cmd == "open_docs") {
        wchar_t directory[MAX_PATH]{};
        GetModuleFileNameW(nullptr, directory, MAX_PATH);
        PathRemoveFileSpecW(directory);
        std::wstring docs = std::wstring(directory) + L"\\docs";
        ShellExecuteW(hwnd_, L"open", docs.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
}

void WebViewWindow::PushTelemetryToUi() {
    if (!webview_) return;
    auto t = engine_.GetTelemetry();
    auto logs = Logger::Instance().GetRecentLines(35);

    std::ostringstream oss;
    oss << std::fixed << std::setprecision(2);
    oss << "window.updateTelemetry({"
        << "\"connected\":" << (t.connected ? "true" : "false") << ","
        << "\"vdd_installed\":" << (t.vdd_installed ? "true" : "false") << ","
        << "\"vdd_problem\":" << t.vdd_problem << ","
        << "\"vdd_active\":" << (t.vdd_active ? "true" : "false") << ","
        << "\"usbmux_available\":" << (t.usbmux_available ? "true" : "false") << ","
        << "\"wired_port\":" << t.wired_port << ","
        << "\"status_text\":\"" << EscapeJson(t.status_text) << "\","
        << "\"device_name\":\"" << EscapeJson(t.device_name) << "\","
        << "\"active_transport\":\"" << EscapeJson(t.active_transport) << "\","
        << "\"active_width\":" << t.active_width << ","
        << "\"active_height\":" << t.active_height << ","
        << "\"active_hz\":" << t.active_hz << ","
        << "\"native_width\":" << t.native_width << ","
        << "\"native_height\":" << t.native_height << ","
        << "\"active_codec\":" << static_cast<unsigned>(t.active_codec) << ","
        << "\"active_color_space\":" << static_cast<unsigned>(t.active_color_space) << ","
        << "\"active_chroma_mode\":" << static_cast<unsigned>(t.active_chroma_mode) << ","
        << "\"host_fps\":" << t.host_fps << ","
        << "\"negotiated_rate_known\":" << (t.negotiated_rate_state != 0 ? "true" : "false") << ","
        << "\"negotiated_rate_state\":" << static_cast<unsigned>(t.negotiated_rate_state) << ","
        << "\"link_rate_mbps\":" << t.negotiated_rate_mbps << ","
        << "\"physical_capability_known\":" << (t.physical_capability_known ? "true" : "false") << ","
        << "\"physical_rate_mbps\":" << t.physical_rate_mbps << ","
        << "\"fps\":" << t.fps << ","
        << "\"bitrate_mbps\":" << t.bitrate_mbps << ","
        << "\"capture_ms\":" << t.capture_ms << ","
        << "\"convert_ms\":" << t.convert_ms << ","
        << "\"encode_ms\":" << t.encode_ms << ","
        << "\"transfer_ms\":" << t.transfer_ms << ","
        << "\"decode_ms\":" << t.decode_ms << ","
        << "\"render_ms\":" << t.render_ms << ","
        << "\"has_client_decode_queue_wait\":" << (t.has_client_decode_queue_wait ? "true" : "false") << ","
        << "\"client_decode_queue_wait_ms\":" << (static_cast<double>(t.client_decode_queue_wait_us) / 1000.0) << ","
        << "\"has_client_stats\":" << (t.has_client_stats ? "true" : "false") << ","
        << "\"client_hw_decode\":" << (t.client_hw_decode ? "true" : "false") << ","
        << "\"has_client_output_metadata\":" << (t.has_client_output_metadata ? "true" : "false") << ","
        << "\"client_output_flags\":" << t.client_output_flags << ","
        << "\"client_output_width\":" << t.client_output_width << ","
        << "\"client_output_height\":" << t.client_output_height << ","
        << "\"output_verdict_state\":" << static_cast<unsigned>(t.output_verdict_state) << ","
        << "\"output_verdict_reasons\":" << t.output_verdict_reasons << ","
        << "\"logs\":[";
    for (size_t i = 0; i < logs.size(); ++i) {
        if (i > 0) oss << ",";
        oss << "\"" << EscapeJson(logs[i]) << "\"";
    }
    oss << "]});";

    std::wstring script = Utf8ToWide(oss.str());
    webview_->ExecuteScript(script.c_str(), nullptr);
}

} // namespace tetherxdr

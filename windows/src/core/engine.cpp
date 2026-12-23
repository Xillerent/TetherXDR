#include "core/engine.h"
#include "output_verdict.h"
#include "core/usb_link_diagnostic.h"
#include "core/clock.h"
#include "core/logger.h"
#include "core/webrtc_settings_store.h"
#include "encode/webrtc_feedback.h"
#include "encode/webrtc_profile.h"
#include "transport/usbmux_client.h"
#include "transport/wired_port_candidates.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <cwctype>
#include <thread>
#include <shellscalingapi.h>
#include <dxgi1_6.h>

namespace {
using SteadyClock = std::chrono::steady_clock;
constexpr auto kUserDisplaySettings = L"Software\\TetherXDR";
bool IsAppDesktopActive() {
    const HDESK input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!input) return false;
    wchar_t inputName[256]{}, appName[256]{};
    const bool sameDesktop =
        GetUserObjectInformationW(input, UOI_NAME, inputName, sizeof(inputName), nullptr) &&
        GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_NAME,
                                  appName, sizeof(appName), nullptr) &&
        CompareStringOrdinal(inputName, -1, appName, -1, TRUE) == CSTR_EQUAL;
    CloseDesktop(input);
    return sameDesktop;
}

tetherxdr::WebRtcQualityPayload ReadWebRtcQuality(const std::vector<uint8_t>& hello,
                                                const tetherxdr::HelloReqPayload& device) {
    tetherxdr::WebRtcQualityPayload quality{};
    constexpr auto helloSize = sizeof(tetherxdr::HelloReqPayload);
    constexpr auto legacyQualitySize = offsetof(tetherxdr::WebRtcQualityPayload, color_quality);
    constexpr auto colorQualitySize = offsetof(tetherxdr::WebRtcQualityPayload, target_bitrate_mbps);
    if (hello.size() < helloSize + legacyQualitySize) return quality;
    const auto tailSize = hello.size() - helloSize;
    const auto qualitySize = tailSize >= sizeof(quality) ? sizeof(quality)
        : tailSize >= colorQualitySize ? colorQualitySize : legacyQualitySize;
    std::memcpy(&quality, hello.data() + helloSize, qualitySize);
    if (quality.target_bitrate_mbps > 200) quality.target_bitrate_mbps = 0;
    if (quality.color_quality > 2) quality.color_quality = 0;
    if (quality.width == UINT16_MAX && quality.height == UINT16_MAX) {
        quality.width = device.native_width & ~1u;
        quality.height = device.native_height & ~1u;
        if (quality.width < 960 || quality.width > 3840 || quality.height < 540 || quality.height > 2160 ||
            quality.width < quality.height) {
            quality.width = quality.height = 0;
        }
    } else if (!((quality.width == 960 && quality.height == 540) ||
          (quality.width == 1280 && quality.height == 720) ||
          (quality.width == 1920 && quality.height == 1080))) {
        quality.width = quality.height = 0;
    }
    if (quality.fps != 30 && quality.fps != 60 && quality.fps != 90 && quality.fps != 120) quality.fps = 0;
    if (quality.fps > device.max_refresh_hz) quality.fps = 0;
    return quality;
}

struct PhysicalDisplayRecord {
    tetherxdr::DisplayTargetEntry wire{};
    tetherxdr::MonitorTargetInfo monitor{};
};

std::string WideToUtf8Fixed(const std::wstring& value, char* out, size_t capacity) {
    if (!out || capacity == 0) return {};
    out[0] = '\0';
    if (value.empty() || value.size() > INT_MAX) return {};
    const int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
                                           static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (count <= 0) return {};
    std::string utf8(static_cast<size_t>(count), '\0');
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
                             static_cast<int>(value.size()), utf8.data(), count, nullptr, nullptr)) return {};
    size_t length = std::min(utf8.size(), capacity - 1);
    while (length < utf8.size() && length && (static_cast<unsigned char>(utf8[length]) & 0xC0) == 0x80) --length;
    std::memcpy(out, utf8.data(), length);
    out[length] = '\0';
    return std::string(out, length);
}

bool IsDisplayHdr(const std::wstring& deviceName) {
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;
    for (UINT ai = 0;; ++ai) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(ai, &adapter) == DXGI_ERROR_NOT_FOUND) break;
        for (UINT oi = 0;; ++oi) {
            Microsoft::WRL::ComPtr<IDXGIOutput> output;
            if (adapter->EnumOutputs(oi, &output) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_OUTPUT_DESC desc{};
            if (FAILED(output->GetDesc(&desc)) || deviceName != desc.DeviceName) continue;
            Microsoft::WRL::ComPtr<IDXGIOutput6> output6;
            DXGI_OUTPUT_DESC1 desc1{};
            if (SUCCEEDED(output.As(&output6)) && SUCCEEDED(output6->GetDesc1(&desc1)))
                return desc1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 ||
                       desc1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
            return false;
        }
    }
    return false;
}

std::wstring LowerWide(std::wstring value) {
    std::transform(value.begin(), value.end(), value.begin(), [](wchar_t ch) { return static_cast<wchar_t>(std::towlower(ch)); });
    return value;
}

std::unordered_map<std::wstring, std::wstring> QueryActiveDisplayFriendlyNames(std::unordered_set<std::wstring>& vddSources) {
    std::unordered_map<std::wstring, std::wstring> result;
    UINT32 pathCount = 0, modeCount = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS || pathCount == 0) return result;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr) != ERROR_SUCCESS) return result;
    for (UINT32 i = 0; i < pathCount; ++i) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
        source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        source.header.size = sizeof(source);
        source.header.adapterId = paths[i].sourceInfo.adapterId;
        source.header.id = paths[i].sourceInfo.id;
        DISPLAYCONFIG_TARGET_DEVICE_NAME target{};
        target.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
        target.header.size = sizeof(target);
        target.header.adapterId = paths[i].targetInfo.adapterId;
        target.header.id = paths[i].targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS ||
            DisplayConfigGetDeviceInfo(&target.header) != ERROR_SUCCESS) continue;
        const std::wstring friendly = target.monitorFriendlyDeviceName;
        const auto loweredFriendly = LowerWide(friendly);
        const auto loweredPath = LowerWide(target.monitorDevicePath);
        if (loweredFriendly.find(L"vdd by mtt") != std::wstring::npos || loweredPath.find(L"mttvdd") != std::wstring::npos) {
            vddSources.insert(source.viewGdiDeviceName);
            continue;
        }
        if (friendly.empty()) continue;
        result.emplace(source.viewGdiDeviceName, friendly);
    }
    return result;
}

std::vector<PhysicalDisplayRecord> EnumeratePhysicalDisplays() {
    std::vector<PhysicalDisplayRecord> displays;
    std::unordered_set<std::wstring> vddSources;
    const auto ccdNames = QueryActiveDisplayFriendlyNames(vddSources);
    struct Context {
        std::vector<PhysicalDisplayRecord>* out;
        const std::unordered_set<std::wstring>* vddSources;
        const std::unordered_map<std::wstring, std::wstring>* ccdNames;
    } context{&displays, &vddSources, &ccdNames};
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR handle, HDC, LPRECT, LPARAM data) -> BOOL {
        auto* context = reinterpret_cast<Context*>(data);
        MONITORINFOEXW info{};
        info.cbSize = sizeof(info);
        if (!GetMonitorInfoW(handle, &info)) return TRUE;
        if (context->vddSources->contains(info.szDevice)) return TRUE;
        DISPLAY_DEVICEW dev{};
        dev.cb = sizeof(dev);
        std::wstring friendly = info.szDevice;
        if (EnumDisplayDevicesW(info.szDevice, 0, &dev, 0) && dev.DeviceString[0]) friendly = dev.DeviceString;
        const auto ccd = context->ccdNames->find(info.szDevice);
        if (ccd != context->ccdNames->end()) friendly = ccd->second;
        if ((dev.StateFlags & DISPLAY_DEVICE_MIRRORING_DRIVER) ||
            friendly.find(L"MttVDD") != std::wstring::npos ||
            friendly.find(L"TetherXDR Virtual") != std::wstring::npos) return TRUE;
        const uint32_t width = static_cast<uint32_t>(info.rcMonitor.right - info.rcMonitor.left);
        const uint32_t height = static_cast<uint32_t>(info.rcMonitor.bottom - info.rcMonitor.top);
        if (width < 2 || height < 2 || width > 65535 || height > 65535) return TRUE;
        PhysicalDisplayRecord rec{};
        rec.monitor.found = true;
        rec.monitor.device_name = info.szDevice;
        rec.monitor.friendly_name = friendly;
        rec.monitor.desktop_rect = info.rcMonitor;
        rec.monitor.width = width;
        rec.monitor.height = height;
        WideToUtf8Fixed(info.szDevice, rec.wire.id, sizeof(rec.wire.id));
        WideToUtf8Fixed(friendly, rec.wire.name, sizeof(rec.wire.name));
        rec.wire.width = static_cast<uint16_t>(width);
        rec.wire.height = static_cast<uint16_t>(height);
        rec.wire.flags = (info.dwFlags & MONITORINFOF_PRIMARY) ? 1u : 0u;
        using GetScaleFn = HRESULT(WINAPI*)(HMONITOR, DEVICE_SCALE_FACTOR*);
        static HMODULE shcore = LoadLibraryW(L"shcore.dll");
        static auto getScale = shcore ? reinterpret_cast<GetScaleFn>(GetProcAddress(shcore, "GetScaleFactorForMonitor")) : nullptr;
        DEVICE_SCALE_FACTOR factor = SCALE_100_PERCENT;
        if (getScale && SUCCEEDED(getScale(handle, &factor))) rec.wire.scale = static_cast<uint16_t>(factor);
        else rec.wire.scale = 100;
        DEVMODEW mode{};
        mode.dmSize = sizeof(mode);
        if (EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode))
            rec.wire.refresh_hz = static_cast<uint16_t>(std::min<DWORD>(mode.dmDisplayFrequency, 65535));
        if (IsDisplayHdr(info.szDevice)) rec.wire.flags |= 2u;
        context->out->push_back(std::move(rec));
        return context->out->size() < tetherxdr::kMaxDisplayTargets ? TRUE : FALSE;
    }, reinterpret_cast<LPARAM>(&context));
    return displays;
}

bool FindLiveMonitorByDevice(const std::wstring& deviceName, tetherxdr::MonitorTargetInfo& out) {
    struct Context { const std::wstring* name; tetherxdr::MonitorTargetInfo* out; bool found = false; } context{&deviceName, &out};
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR handle, HDC, LPRECT, LPARAM data) -> BOOL {
        auto* ctx = reinterpret_cast<Context*>(data);
        MONITORINFOEXW info{};
        info.cbSize = sizeof(info);
        if (!GetMonitorInfoW(handle, &info) || *ctx->name != info.szDevice) return TRUE;
        ctx->out->found = true;
        ctx->out->device_name = info.szDevice;
        ctx->out->desktop_rect = info.rcMonitor;
        ctx->out->width = static_cast<uint32_t>(info.rcMonitor.right - info.rcMonitor.left);
        ctx->out->height = static_cast<uint32_t>(info.rcMonitor.bottom - info.rcMonitor.top);
        ctx->found = true;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&context));
    return context.found;
}

bool WirelessSizeMatchesSession(const tetherxdr::WirelessProfilePayload& profile, uint16_t nativeWidth, uint16_t nativeHeight) {
    return (profile.width == 1920 && profile.height == 1080) ||
           (profile.width == 2560 && profile.height == 1440) ||
           (profile.width == nativeWidth && profile.height == nativeHeight);
}

// A quiet secondary display is still an active USB session. Request system
// availability only while streaming on the interactive desktop. Do not keep
// the PC display on, override a manual sleep, or change USB power policy.
class UsbStreamingActivity {
public:
    ~UsbStreamingActivity() { Update(false); }

    void Update(bool active) {
        if (active == requested_) return;
        requested_ = active;
        if (!SetThreadExecutionState(active ? ES_CONTINUOUS | ES_SYSTEM_REQUIRED : ES_CONTINUOUS))
            TXDR_LOG_WARN("Windows could not update the USB streaming idle request.");
    }
private:
    bool requested_ = false;
};

class FrameDeadlineWaiter {
public:
    FrameDeadlineWaiter() {
        // CREATE_WAITABLE_TIMER_HIGH_RESOLUTION (Windows 10 1803+).
        timer_ = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002UL,
                                        TIMER_MODIFY_STATE | SYNCHRONIZE);
    }

    ~FrameDeadlineWaiter() {
        if (timer_) CloseHandle(timer_);
    }

    void WaitUntil(SteadyClock::time_point deadline) const {
        if (!timer_) {
            std::this_thread::sleep_until(deadline);
            return;
        }

        while (true) {
            const auto remaining = deadline - SteadyClock::now();
            if (remaining <= SteadyClock::duration::zero()) return;

            const auto remainingNs = std::chrono::duration_cast<std::chrono::nanoseconds>(remaining).count();
            LARGE_INTEGER dueTime{};
            dueTime.QuadPart = -((remainingNs + 99) / 100); // Relative time in 100ns units, rounded up.
            if (!SetWaitableTimer(timer_, &dueTime, 0, nullptr, nullptr, FALSE) ||
                WaitForSingleObject(timer_, INFINITE) != WAIT_OBJECT_0) {
                std::this_thread::sleep_until(deadline);
                return;
            }
        }
    }

private:
    HANDLE timer_ = nullptr;
};
} // namespace

namespace tetherxdr {

TetherEngine::TetherEngine() {
    LoadWebRtcSettings(config_.webrtc);
    DWORD pcmAudio = 1;
    DWORD pcmSize = sizeof(pcmAudio);
    if (RegGetValueW(HKEY_CURRENT_USER, kUserDisplaySettings, L"LowLatencyAudio", RRF_RT_REG_DWORD,
                     nullptr, &pcmAudio, &pcmSize) == ERROR_SUCCESS)
        config_.audio_enabled = pcmAudio != 0;
    host_audio_enabled_.store(config_.audio_enabled);
    DWORD wiredAuto = 1;
    DWORD wiredPort = kDefaultTcpPort;
    DWORD size = sizeof(wiredAuto);
    if (RegGetValueW(HKEY_CURRENT_USER, kUserDisplaySettings, L"WiredAutoPort", RRF_RT_REG_DWORD,
                     nullptr, &wiredAuto, &size) == ERROR_SUCCESS) config_.wired_auto_port = wiredAuto != 0;
    size = sizeof(wiredPort);
    if (RegGetValueW(HKEY_CURRENT_USER, kUserDisplaySettings, L"WiredPreferredPort", RRF_RT_REG_DWORD,
                     nullptr, &wiredPort, &size) == ERROR_SUCCESS &&
        IsValidWiredPortSettings(config_.wired_auto_port, static_cast<int>(wiredPort)))
        config_.wired_preferred_port = static_cast<uint16_t>(wiredPort);
    config_.tcp_port = config_.wired_preferred_port;
    DWORD placement = 0;
    size = sizeof(placement);
    if (RegGetValueW(HKEY_CURRENT_USER, kUserDisplaySettings, L"DisplayPlacement", RRF_RT_REG_DWORD,
                     nullptr, &placement, &size) == ERROR_SUCCESS && placement <= static_cast<DWORD>(VirtualDisplayPlacement::LeftOfPrimary)) {
        config_.display_placement = static_cast<VirtualDisplayPlacement>(placement);
    }
    RECT saved{};
    size = sizeof(saved);
    if (RegGetValueW(HKEY_CURRENT_USER, kUserDisplaySettings, L"DisplayRect", RRF_RT_REG_BINARY,
                     nullptr, &saved, &size) == ERROR_SUCCESS && size == sizeof(saved) &&
        saved.left < saved.right && saved.top < saved.bottom) remembered_display_rect_ = saved;
    transport_.SetPacketCallback([this](const PacketHeader& hdr, const std::vector<uint8_t>& payload) {
        HandleIncomingPacket(hdr, payload);
    });
    transport_.SetDisconnectCallback([this]() {
        HandleClientDisconnected();
    });
}

TetherEngine::~TetherEngine() {
    Stop();
}

bool TetherEngine::Start() {
    if (running_.load()) return true;
    if (!input_.Initialize()) {
        TXDR_LOG_WARN("Synthetic pen and touch injection are unavailable; video will continue without remote input.");
    }

    {
        std::lock_guard<std::mutex> lk(tel_mu_);
        telemetry_.vdd_installed = vdd_.IsDriverInstalled();
        telemetry_.usbmux_available = UsbMuxClient::IsServiceAvailable();
    }

    running_.store(true);
    worker_thread_ = std::thread(&TetherEngine::MainLoop, this);
    TXDR_LOG_INFO("TetherEngine started. Waiting for wired iPad Pro (Auto: Wired NIC -> usbmuxd).");
    return true;
}

void TetherEngine::Stop() {
    if (!running_.exchange(false)) return;
    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }
    transport_.Disconnect();
    transport_.StopWireless();
    StopStreamingPipeline();
    input_.Shutdown();
    ReleaseVirtualKeyboard();
    vdd_.DeactivateVirtualDisplay();
    if (GetConfig().auto_vdd_manage) vdd_.EnsureVirtualDisplayDetached();
}

AppConfig TetherEngine::GetConfig() {
    std::lock_guard<std::mutex> lk(cfg_mu_);
    return config_;
}

void TetherEngine::UpdateConfig(const AppConfig& newCfg, bool saveWiredPortSettings) {
    AppConfig normalized = newCfg;
    if (!IsValidWiredPortSettings(normalized.wired_auto_port, normalized.wired_preferred_port))
        normalized.wired_preferred_port = kDefaultTcpPort;
    normalized.tcp_port = normalized.wired_preferred_port;
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        const auto& prev = config_;
        if ((prev.pen_input_enabled && !newCfg.pen_input_enabled) ||
            (prev.touch_input_enabled && !newCfg.touch_input_enabled)) {
            input_.ResetActivePointers();
        }
        // WebView restores the wireless preferences asynchronously. A USB
        // stream can already have its first frame by then. Only the next
        // wireless listener needs those settings, not the live USB tunnel.
        const bool wirelessChanged = prev.wireless_pairing_key != normalized.wireless_pairing_key ||
            prev.wireless_relay != normalized.wireless_relay || prev.webrtc != normalized.webrtc;
        if (prev.transport_mode != normalized.transport_mode || prev.tcp_port != normalized.tcp_port ||
            prev.wired_auto_port != normalized.wired_auto_port || prev.wired_preferred_port != normalized.wired_preferred_port ||
            prev.wired_nic_ip != normalized.wired_nic_ip ||
            (wirelessChanged && transport_.ActiveType() != ActiveTransport::Usb)) {
            reconnect_requested_.store(true);
        }
        if (prev.width != normalized.width || prev.height != normalized.height || prev.refresh_hz != normalized.refresh_hz ||
            prev.codec != normalized.codec || prev.chroma_mode != normalized.chroma_mode || prev.color_space != normalized.color_space ||
            prev.bitrate_mbps != normalized.bitrate_mbps ||
            prev.mirror_mode != normalized.mirror_mode || prev.auto_vdd_manage != normalized.auto_vdd_manage ||
            prev.display_placement != normalized.display_placement) {
            reconfig_requested_.store(true);
        }
        if (prev.audio_enabled != normalized.audio_enabled) {
            host_audio_enabled_.store(normalized.audio_enabled);
            pcm_state_dirty_.store(true);
            const DWORD enabled = normalized.audio_enabled ? 1 : 0;
            if (RegSetKeyValueW(HKEY_CURRENT_USER, kUserDisplaySettings, L"LowLatencyAudio", REG_DWORD,
                                &enabled, sizeof(enabled)) != ERROR_SUCCESS)
                TXDR_LOG_WARN("Could not save the low-latency audio preference.");
        }
        if (prev.display_placement != newCfg.display_placement) {
            const auto placement = static_cast<DWORD>(normalized.display_placement);
            if (RegSetKeyValueW(HKEY_CURRENT_USER, kUserDisplaySettings, L"DisplayPlacement", REG_DWORD,
                                &placement, sizeof(placement)) != ERROR_SUCCESS)
                TXDR_LOG_WARN("Could not save the virtual display placement preference.");
        }
        config_ = normalized;
    }
    const DWORD automatic = normalized.wired_auto_port ? 1 : 0;
    const DWORD port = normalized.wired_preferred_port;
    if (saveWiredPortSettings) {
        HKEY settingsKey = nullptr;
        bool savedWiredPorts = false;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, kUserDisplaySettings, 0, nullptr, 0, KEY_SET_VALUE,
                            nullptr, &settingsKey, nullptr) == ERROR_SUCCESS) {
            const LONG autoRc = RegSetValueExW(settingsKey, L"WiredAutoPort", 0, REG_DWORD,
                                               reinterpret_cast<const BYTE*>(&automatic), sizeof(automatic));
            const LONG portRc = RegSetValueExW(settingsKey, L"WiredPreferredPort", 0, REG_DWORD,
                                               reinterpret_cast<const BYTE*>(&port), sizeof(port));
            savedWiredPorts = autoRc == ERROR_SUCCESS && portRc == ERROR_SUCCESS;
            RegCloseKey(settingsKey);
        }
        if (!savedWiredPorts)
            TXDR_LOG_WARN("Could not persist the wired port preferences.");
    }
    TXDR_LOG_INFO("Configuration updated: " + std::to_string(normalized.width) + "x" +
                  std::to_string(normalized.height) + "@" + std::to_string(normalized.refresh_hz) +
                  "Hz bitrate=" + std::to_string(normalized.bitrate_mbps) + "Mbps");
}

void TetherEngine::ForceReconnect() {
    reconnect_requested_.store(true);
}

void TetherEngine::NotifyPowerEvent(bool isSuspendingOrLocked) {
    suspended_or_locked_.store(isSuspendingOrLocked);
    if (isSuspendingOrLocked) {
        input_.ResetActivePointers();
        ReleaseVirtualKeyboard();
    }
    if (transport_.IsConnected()) {
        DisplayStatePayload st{};
        st.state = static_cast<uint8_t>(isSuspendingOrLocked ? DisplayPowerState::PcLockedOrSleep : DisplayPowerState::Active);
        transport_.SendPacket(PacketType::DisplayState, &st, sizeof(st));
        // Reassert the current power state on the stream thread, including
        // transitions delivered while the client was returning to foreground.
        display_state_retry_.store(true);
    }
    if (!isSuspendingOrLocked) {
        TXDR_LOG_INFO("System resumed/unlocked -> verifying wired link & requesting IDR.");
        idr_requested_.store(true);
        if (!transport_.IsConnected()) {
            reconnect_requested_.store(true);
        }
    }
}

LiveTelemetry TetherEngine::GetTelemetry() {
    std::lock_guard<std::mutex> lk(tel_mu_);
    return telemetry_;
}

void TetherEngine::HandleIncomingPacket(const PacketHeader& hdr, const std::vector<uint8_t>& payload) {
    auto type = static_cast<PacketType>(hdr.type);
    if (type == PacketType::InputText) {
        InputTextResultPayload textResult{hdr.seq_id, 1};
        if (payload.empty() || payload.size() > kMaxInputTextBytes) {
            if (transport_.IsConnected()) transport_.SendPacket(PacketType::InputTextResult, &textResult, sizeof(textResult));
            return;
        }
        std::lock_guard<std::mutex> lock(keyboard_mu_);
        if (input_target_ready_.load() && transport_.IsConnected() &&
            !suspended_or_locked_.load() && !desktop_input_paused_.load())
            textResult.status = keyboard_.SendText(payload) ? 0 : 1;
        if (transport_.IsConnected()) transport_.SendPacket(PacketType::InputTextResult, &textResult, sizeof(textResult));
        return;
    }
    if (type == PacketType::InputKeyboard) {
        if (payload.size() > kVirtualKeyboardKeyCount) return;
        std::lock_guard<std::mutex> lock(keyboard_mu_);
        if (!input_target_ready_.load() || !transport_.IsConnected() ||
            suspended_or_locked_.load() || desktop_input_paused_.load()) return;
        if (keyboard_.SetPressedKeys(payload)) {
            last_keyboard_packet_us_ = payload.empty() ? 0 : MonotonicClock::NowMicros();
        } else {
            static thread_local uint64_t lastWarning = 0;
            const auto now = MonotonicClock::NowMicros();
            if (!lastWarning || now - lastWarning >= 5000000ULL) {
                TXDR_LOG_WARN("Keyboard snapshot rejected or not fully applied by Windows.");
                lastWarning = now;
            }
            // Bound cleanup even if Windows only accepted part of the first snapshot.
            if (!last_keyboard_packet_us_) last_keyboard_packet_us_ = now;
        }
        return;
    }
    if (type == PacketType::InputMouseRecenter &&
        (!input_target_ready_.load() || suspended_or_locked_.load() || desktop_input_paused_.load())) {
        const uint8_t status = 1;
        if (payload.empty() && transport_.IsConnected())
            transport_.SendPacket(PacketType::MouseRecenterStatus, &status, sizeof(status));
        return;
    }
    const bool isInput = type == PacketType::InputPen || type == PacketType::InputTouch ||
                         type == PacketType::InputReset || type == PacketType::InputMouseRecenter || type == PacketType::InputMouse ||
                         type == PacketType::InputMouseRelative || type == PacketType::InputMouseMode ||
                         type == PacketType::InputMouseWheel || type == PacketType::CursorPresentation;
    if (isInput) {
        if (!input_target_ready_.load() || !transport_.IsConnected() ||
            suspended_or_locked_.load() || desktop_input_paused_.load()) return;
    } else if (type != PacketType::HelloReq && type != PacketType::HostDisconnectReq &&
               type != PacketType::ClientBackground && type != PacketType::WirelessProfile &&
               !((type == PacketType::WirelessPairingReq || type == PacketType::Pong) && hello_received_.load()) &&
               type != PacketType::AudioPreference &&
               type != PacketType::DisplayTargetsRequest && type != PacketType::SelectDisplayTarget &&
               !streaming_active_.load()) {
        return;
    }
    static const bool traceInput = GetEnvironmentVariableW(L"TETHERXDR_INPUT_TRACE", nullptr, 0) != 0;
    switch (type) {
    case PacketType::DisplayTargetsRequest: {
        if (!payload.empty() || !hello_received_.load()) break;
        const auto targets = EnumeratePhysicalDisplays();
        std::vector<uint8_t> bytes(sizeof(DisplayTargetsHeader) + targets.size() * sizeof(DisplayTargetEntry));
        DisplayTargetsHeader header{static_cast<uint16_t>(targets.size())};
        std::memcpy(bytes.data(), &header, sizeof(header));
        for (size_t i = 0; i < targets.size(); ++i)
            std::memcpy(bytes.data() + sizeof(header) + i * sizeof(DisplayTargetEntry), &targets[i].wire, sizeof(DisplayTargetEntry));
        transport_.SendPacket(PacketType::DisplayTargets, bytes.data(), static_cast<uint32_t>(bytes.size()));
        auto status = SnapshotDisplayStatus();
        transport_.SendPacket(PacketType::DisplayTargetStatus, &status, sizeof(status));
        break;
    }
    case PacketType::SelectDisplayTarget: {
        if (!hello_received_.load()) break;
        if (payload.size() != sizeof(SelectDisplayTargetPayload)) {
            uint32_t requestId = 0;
            if (payload.size() >= sizeof(requestId)) std::memcpy(&requestId, payload.data(), sizeof(requestId));
            const auto invalid = SnapshotDisplayStatus(requestId, 1);
            transport_.SendPacket(PacketType::DisplayTargetStatus, &invalid, sizeof(invalid));
            break;
        }
        SelectDisplayTargetPayload request{};
        std::memcpy(&request, payload.data(), sizeof(request));
        request.id[sizeof(request.id) - 1] = '\0';
        const bool wantsVirtual = request.id[0] == '\0';
        const auto targets = wantsVirtual ? std::vector<PhysicalDisplayRecord>{} : EnumeratePhysicalDisplays();
        const auto found = std::find_if(targets.begin(), targets.end(), [&](const PhysicalDisplayRecord& item) {
            return std::strncmp(item.wire.id, request.id, sizeof(request.id)) == 0;
        });
        DisplayTargetStatusPayload status{};
        if (!wantsVirtual && found != targets.end()) {
            status.source_width = found->wire.width;
            status.source_height = found->wire.height;
        }
        if ((!wantsVirtual && found == targets.end()) ||
            ((request.output_width == 0) != (request.output_height == 0)) ||
            (request.output_width && (request.output_width < 2 || request.output_height < 2 ||
             request.output_width > 8192 || request.output_height > 8192 ||
             (request.output_width & 1) || (request.output_height & 1))) ||
            (request.scale && (request.scale < 50 || request.scale > 500))) {
            status = SnapshotDisplayStatus(request.request_id, 1);
            transport_.SendPacket(PacketType::DisplayTargetStatus, &status, sizeof(status));
            break;
        }
        if (!wantsVirtual) {
            const uint32_t defaultW = found->wire.width & ~1u;
            const uint32_t defaultH = found->wire.height & ~1u;
            const uint32_t chosenW = request.output_width ? request.output_width : defaultW;
            const uint32_t chosenH = request.output_height ? request.output_height : defaultH;
            const uint64_t ratioError = std::llabs(static_cast<int64_t>(chosenW) * found->wire.height -
                                                   static_cast<int64_t>(chosenH) * found->wire.width);
            const uint64_t ratioBase = static_cast<uint64_t>(found->wire.width) * chosenH;
            if (found->wire.width > 8192 || found->wire.height > 8192 || chosenW < 2 || chosenH < 2 ||
                ratioBase == 0 || ratioError * 200 > ratioBase) {
                status = SnapshotDisplayStatus(request.request_id, 1);
                transport_.SendPacket(PacketType::DisplayTargetStatus, &status, sizeof(status));
                break;
            }
        }
        const auto cfg = GetConfig();
        const uint16_t sourceW = wantsVirtual ? cfg.width : found->wire.width;
        const uint16_t sourceH = wantsVirtual ? cfg.height : found->wire.height;
        const uint16_t desiredOutputW = wantsVirtual ? cfg.width : request.output_width ? request.output_width : static_cast<uint16_t>(sourceW & ~1u);
        const uint16_t desiredOutputH = wantsVirtual ? cfg.height : request.output_height ? request.output_height : static_cast<uint16_t>(sourceH & ~1u);
        const uint16_t desiredScale = wantsVirtual ? 100 : request.scale ? request.scale : found->wire.scale;
        bool switchPending = false;
        bool immediateSuccess = false;
        {
            std::lock_guard<std::mutex> lock(mirror_mu_);
            switchPending = mirror_switch_pending_;
            if (!switchPending) {
                const bool sameRequested = display_selection_explicit_ &&
                    physical_mirror_active_ == !wantsVirtual &&
                    (wantsVirtual || (physical_mirror_id_ == request.id &&
                     mirror_output_width_ == desiredOutputW && mirror_output_height_ == desiredOutputH &&
                     mirror_scale_ == desiredScale));
                const bool sameApplied = applied_physical_mirror_active_ == !wantsVirtual &&
                    (wantsVirtual || (applied_physical_mirror_id_ == request.id &&
                     applied_output_width_ == desiredOutputW && applied_output_height_ == desiredOutputH &&
                     applied_scale_ == desiredScale));
                if (sameRequested && sameApplied && streaming_active_.load()) {
                    mirror_request_id_ = request.request_id;
                    immediateSuccess = true;
                } else {
                    physical_mirror_active_ = !wantsVirtual;
                    display_selection_explicit_ = true;
                    physical_mirror_id_ = wantsVirtual ? std::string{} : request.id;
                    mirror_output_width_ = desiredOutputW;
                    mirror_output_height_ = desiredOutputH;
                    mirror_scale_ = desiredScale;
                    mirror_request_id_ = request.request_id;
                    mirror_switch_pending_ = true;
                    ++mirror_request_version_;
                }
            } else if (wantsVirtual) {
                // An explicit extension reset has priority over any in-flight mirror switch.
                physical_mirror_active_ = false;
                display_selection_explicit_ = true;
                physical_mirror_id_.clear();
                mirror_output_width_ = desiredOutputW;
                mirror_output_height_ = desiredOutputH;
                mirror_scale_ = desiredScale;
                mirror_request_id_ = request.request_id;
                ++mirror_request_version_;
            }
        }
        if (switchPending && !wantsVirtual) {
            status = SnapshotDisplayStatus(request.request_id, 3);
            transport_.SendPacket(PacketType::DisplayTargetStatus, &status, sizeof(status));
            break;
        }
        if (immediateSuccess) {
            status = SnapshotDisplayStatus(request.request_id, 0);
            transport_.SendPacket(PacketType::DisplayTargetStatus, &status, sizeof(status));
        } else {
            reconfig_requested_.store(true);
        }
        break;
    }
    case PacketType::WirelessPairingReq: {
        if (transport_.ActiveType() != ActiveTransport::Usb || !payload.empty()) break;
        const auto cfg = GetConfig();
        WirelessPairingInfoPayload pairing{};
        if (cfg.wireless_pairing_key.size() == sizeof(pairing.key)) {
            std::memcpy(pairing.key, cfg.wireless_pairing_key.data(), sizeof(pairing.key));
            const auto addresses = WirelessHostAddresses();
            if (!addresses.empty()) std::memcpy(pairing.direct_address, addresses.front().data(), addresses.front().size());
            std::memcpy(pairing.relay_address, cfg.wireless_relay.data(),
                        std::min(cfg.wireless_relay.size(), sizeof(pairing.relay_address) - 1));
        }
        transport_.SendPacket(PacketType::WirelessPairingInfo, &pairing, sizeof(pairing));
        break;
    }
    case PacketType::WiredBitrate: {
        if (!hello_received_.load() || transport_.IsWireless() ||
            payload.size() != sizeof(WiredBitratePayload)) break;
        WiredBitratePayload request{};
        std::memcpy(&request, payload.data(), sizeof(request));
        if (IsValidWiredBitrate(request)) wired_bitrate_mbps_.store(request.mbps);
        break;
    }
    case PacketType::WirelessProfile: {
        if (!transport_.IsWireless() || transport_.IsWebRtc() || payload.size() != sizeof(WirelessProfilePayload)) break;
        WirelessProfilePayload requested;
        std::memcpy(&requested, payload.data(), sizeof(requested));
        if (!IsValidWirelessProfile(requested)) break;
        std::lock_guard<std::mutex> lk(cfg_mu_);
        if (hello_received_.load() && !WirelessSizeMatchesSession(requested, session_native_width_, session_native_height_)) break;
        if (wireless_profile_ != requested) {
            wireless_profile_ = requested;
            reconfig_requested_.store(true);
        }
        break;
    }
    case PacketType::HelloReq: {
        if (payload.size() >= sizeof(HelloReqPayload) && !hello_received_.load()) {
            // Display selections are scoped to one authenticated transport session.
            // A reconnect after a background hold must never inherit an iPad-selected
            // physical target; manually configured legacy mirror mode remains intact.
            {
                std::lock_guard<std::mutex> lock(mirror_mu_);
                if (display_selection_explicit_ || physical_mirror_active_ || !physical_mirror_id_.empty()) {
                    physical_mirror_active_ = false;
                    display_selection_explicit_ = true; // New iPad session defaults to the XDR extension.
                    physical_mirror_id_.clear();
                    mirror_output_width_ = mirror_output_height_ = mirror_scale_ = 0;
                    mirror_request_id_ = 0;
                    mirror_switch_pending_ = false;
                    applied_physical_mirror_active_ = false;
                    applied_physical_mirror_id_.clear();
                    applied_output_width_ = applied_output_height_ = 0;
                    applied_scale_ = 100;
                    ++mirror_request_version_;
                }
            }
            HelloReqPayload req{};
            std::memcpy(&req, payload.data(), sizeof(req));
            req.device_name[63] = '\0';
            if (transport_.IsWebRtc()) {
                transport_.SetWebRtcImmediatePlayout((req.capability_flags & kCapabilityWebRtcImmediatePlayout) != 0);
                std::lock_guard<std::mutex> lk(cfg_mu_);
                web_rtc_quality_ = ReadWebRtcQuality(payload, req);
            } else if (transport_.IsWireless()) {
                std::lock_guard<std::mutex> lk(cfg_mu_);
                session_native_width_ = req.native_width;
                session_native_height_ = req.native_height;
                if (!WirelessSizeMatchesSession(wireless_profile_, session_native_width_, session_native_height_))
                    wireless_profile_ = {};
            }
            TXDR_LOG_INFO(std::string("iPad handshake received: ") + req.device_name +
                          " (" + std::to_string(req.native_width) + "x" + std::to_string(req.native_height) +
                          "@" + std::to_string(req.max_refresh_hz) + "Hz)");

            {
                std::lock_guard<std::mutex> lk(tel_mu_);
                telemetry_.device_name = req.device_name;
                telemetry_.native_width = req.native_width;
                telemetry_.native_height = req.native_height;
            }
            hello_received_.store(true);
        }
        break;
    }

    case PacketType::AudioPreference:
        if (hello_received_.load() && transport_.IsConnected() && !transport_.IsWebRtc() &&
            payload.size() == 1 && payload[0] <= 1) {
            peer_audio_control_.store(true);
            peer_audio_opted_in_.store(payload[0] != 0);
            pcm_state_dirty_.store(true);
        }
        break;

    case PacketType::ClientBackground:
        if (payload.empty() && hello_received_.load()) {
            input_target_ready_.store(false);
            client_backgrounded_.store(true);
        }
        break;

    case PacketType::HostDisconnectReq:
        if (payload.empty() && hello_received_.load()) {
            input_target_ready_.store(false);
            host_disconnect_requested_.store(true);
        }
        break;

    case PacketType::KeyframeReq:
        idr_requested_.store(true);
        break;

    case PacketType::InputMouseRecenter: {
        if (!payload.empty()) break;
        const uint8_t status = input_.RecenterMouse();
        if (status == 0 || status == 3) capture_.SetRemoteMouseMode(true);
        if (transport_.IsConnected())
            transport_.SendPacket(PacketType::MouseRecenterStatus, &status, sizeof(status));
        break;
    }

    case PacketType::InputReset:
        if (payload.empty()) {
            capture_.ClearRemoteMouseActivity();
            capture_.SetCursorMode(0);
            capture_.SetRemoteMouseMode(false);
            input_.SetMouseMode(false);
            const bool ready = input_.RecreateDevices();
            ReleaseVirtualKeyboard();
            if (ready) TXDR_LOG_INFO("Reset Windows pen and touch devices at iPad request.");
            else TXDR_LOG_WARN("iPad input reset did not reinitialize both Windows pointer devices.");
        }
        break;

    case PacketType::InputMouse: {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        if (config_.touch_input_enabled && payload.size() == sizeof(MouseEventPayload)) {
            MouseEventPayload event{};
            std::memcpy(&event, payload.data(), sizeof(event));
            if (std::isnan(event.x) && std::isnan(event.y) && event.buttons <= kMouseButtonMask) {
                capture_.NotifyRemoteMouseActivity();
                input_.InjectMouseButtons(event.buttons);
            } else if (std::isfinite(event.x) && std::isfinite(event.y) && event.x >= 0.0f && event.x <= 1.0f &&
                event.y >= 0.0f && event.y <= 1.0f && event.buttons <= kMouseButtonMask) {
                capture_.NotifyRemoteMouseActivity();
                input_.InjectMouseEvent(event);
            }
        }
        break;
    }

    case PacketType::InputMouseRelative: {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        if (config_.touch_input_enabled && payload.size() == sizeof(MouseRelativePayload)) {
            MouseRelativePayload movement{};
            std::memcpy(&movement, payload.data(), sizeof(movement));
            if (input_.InjectMouseRelative(movement)) capture_.NotifyRemoteMouseActivity();
        }
        break;
    }

    case PacketType::CursorPresentation:
        if (payload.size() == 1 && payload[0] <= 2) capture_.SetCursorMode(payload[0]);
        break;

    case PacketType::InputMouseMode: {
        if (payload.size() == sizeof(MouseModePayload) && payload[0] <= 1) {
            const bool enabled = payload[0] != 0;
            const bool active = input_.SetMouseMode(enabled);
            capture_.SetRemoteMouseMode(enabled && active);
        }
        break;
    }

    case PacketType::InputMouseWheel: {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        if (config_.touch_input_enabled && payload.size() == sizeof(MouseWheelPayload)) {
            MouseWheelPayload wheel{};
            std::memcpy(&wheel, payload.data(), sizeof(wheel));
            input_.InjectMouseWheel(wheel);
        }
        break;
    }

    case PacketType::InputPen: {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        if (config_.pen_input_enabled && payload.size() >= sizeof(PenEventPayload)) {
            PenEventPayload ev{};
            std::memcpy(&ev, payload.data(), sizeof(ev));
            capture_.ClearRemoteMouseActivity();
            if (transport_.IsWebRtc()) {
                if (ev.state == static_cast<uint16_t>(PenEventState::Move)) {
                    const auto now = MonotonicClock::NowMicros();
                    // Coalesced Pencil samples can arrive together on the control channel.
                    if (now - last_webrtc_pen_move_us_ < 2000) break;
                    last_webrtc_pen_move_us_ = now;
                } else {
                    last_webrtc_pen_move_us_ = 0;
                }
            }
            if (traceInput && std::isfinite(ev.pressure)) {
                const auto state = static_cast<PenEventState>(ev.state);
                if (state == PenEventState::Down) {
                    trace_pen_min_ = 1.0f;
                    trace_pen_max_ = 0.0f;
                    trace_pen_moves_ = 0;
                    TXDR_LOG_INFO("[input] Pen down pressure=" + std::to_string(ev.pressure));
                } else if (state == PenEventState::Move) {
                    trace_pen_min_ = std::min(trace_pen_min_, ev.pressure);
                    trace_pen_max_ = std::max(trace_pen_max_, ev.pressure);
                    ++trace_pen_moves_;
                } else if (state == PenEventState::Up) {
                    TXDR_LOG_INFO("[input] Pen up moves=" + std::to_string(trace_pen_moves_) +
                                  " move_pressure_min=" +
                                  std::to_string(trace_pen_moves_ ? trace_pen_min_ : 0.0f) +
                                  " move_pressure_max=" + std::to_string(trace_pen_max_));
                }
            }
            input_.InjectPenEvent(ev);
        }
        break;
    }

    case PacketType::InputTouch: {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        if (config_.touch_input_enabled && payload.size() >= sizeof(TouchBatchHeader)) {
            TouchBatchHeader th{};
            std::memcpy(&th, payload.data(), sizeof(th));
            size_t count = th.count;
            if (payload.size() >= sizeof(TouchBatchHeader) + count * sizeof(TouchPoint)) {
                std::vector<TouchPoint> pts(count);
                if (count > 0) {
                    capture_.ClearRemoteMouseActivity();
                    std::memcpy(pts.data(), payload.data() + sizeof(TouchBatchHeader), count * sizeof(TouchPoint));
                    if (traceInput && std::any_of(pts.begin(), pts.end(),
                        [](const TouchPoint& p) { return p.state == 1 || p.state == 3; })) {
                        TXDR_LOG_INFO("[input] Touch contacts=" + std::to_string(count));
                    }
                    input_.InjectTouchBatch(pts);
                }
            }
        }
        break;
    }

    case PacketType::ClientStats: {
        if (payload.size() >= offsetof(ClientStatsPayload, output_flags)) {
            ClientStatsPayload st{};
            std::memcpy(&st, payload.data(), std::min(payload.size(), sizeof(st)));
            std::lock_guard<std::mutex> lk(tel_mu_);
            telemetry_.has_client_stats = true;
            telemetry_.fps = st.fps;
            telemetry_.decode_ms = static_cast<float>(st.decode_us) / 1000.0f;
            telemetry_.render_ms = static_cast<float>(st.render_us) / 1000.0f;
            telemetry_.transfer_ms = static_cast<float>(st.transfer_us) / 1000.0f;
            telemetry_.client_hw_decode = (st.decoder_is_hw != 0);
            telemetry_.client_thermal_state = st.thermal_state;
            telemetry_.has_client_cadence = payload.size() >= sizeof(st) + sizeof(ClientCadenceStats);
            if (telemetry_.has_client_cadence) {
                std::memcpy(&telemetry_.client_cadence, payload.data() + sizeof(st), sizeof(ClientCadenceStats));
                const auto& cadence = telemetry_.client_cadence;
                if (telemetry_.connected && !transport_.IsWireless() &&
                    wired_decode_recovery_.NeedsKeyframe(MonotonicClock::NowMicros(), telemetry_.host_fps,
                                                         cadence.vsync_hz, cadence.decoded_fps, st.fps)) {
                    idr_requested_.store(true);
                    TXDR_LOG_WARN("Wired decode stalled while host was sending video; requesting fresh HEVC reference frames.");
                }
            }
            telemetry_.has_client_decode_queue_wait = payload.size() >= sizeof(st) + sizeof(ClientCadenceStats) + sizeof(ClientDecodeQueueStats);
            telemetry_.client_decode_queue_wait_us = 0;
            if (telemetry_.has_client_decode_queue_wait) {
                ClientDecodeQueueStats queueStats{};
                std::memcpy(&queueStats, payload.data() + sizeof(st) + sizeof(ClientCadenceStats), sizeof(queueStats));
                telemetry_.client_decode_queue_wait_us = queueStats.mean_wait_us;
            }
            constexpr size_t kClientWebRtcStatsOffset = sizeof(ClientStatsPayload) + sizeof(ClientCadenceStats) + sizeof(ClientDecodeQueueStats);
            if (transport_.IsWebRtc() && payload.size() >= kClientWebRtcStatsOffset + sizeof(ClientWebRtcNetworkStats)) {
                std::memcpy(&client_webrtc_stats_, payload.data() + kClientWebRtcStatsOffset, sizeof(client_webrtc_stats_));
                client_webrtc_stats_us_ = MonotonicClock::NowMicros();
                has_client_webrtc_stats_ = true;
            }
            telemetry_.dropped_frames = st.dropped_frames;
            telemetry_.client_output_flags = st.output_flags;
            if (payload.size() >= sizeof(ClientStatsPayload)) {
                telemetry_.client_output_width = st.output_width;
                telemetry_.client_output_height = st.output_height;
                telemetry_.has_client_output_metadata = st.output_width != 0 && st.output_height != 0;
            }
        }
        break;
    }

    case PacketType::Pong:
        if (payload.size() >= sizeof(PingPongPayload)) {
            PingPongPayload pong{};
            std::memcpy(&pong, payload.data(), sizeof(pong));
            uint64_t expectedPing = pong.host_send_us;
            std::lock_guard<std::mutex> lk(tel_mu_);
            if (expectedPing && ping_sent_us_.compare_exchange_strong(expectedPing, 0)) {
                const uint64_t nowUs = MonotonicClock::NowMicros();
                if (nowUs >= expectedPing) {
                    const uint64_t clientWorkUs = pong.client_send_us >= pong.client_recv_us
                        ? pong.client_send_us - pong.client_recv_us : 0;
                    const uint64_t elapsedUs = nowUs - expectedPing;
                    const uint32_t rttUs = static_cast<uint32_t>(std::min<uint64_t>(
                        elapsedUs > clientWorkUs ? elapsedUs - clientWorkUs : 0, 0xffffffffu));
                    telemetry_.rtt_us = rttUs;
                    last_pong_received_us_ = nowUs;
                }
            }
        }
        break;

    default:
        break;
    }
}

void TetherEngine::ReleaseVirtualKeyboard() {
    std::lock_guard<std::mutex> lock(keyboard_mu_);
    keyboard_.ReleaseAll();
    last_keyboard_packet_us_ = 0;
}

void TetherEngine::PumpVirtualKeyboard(uint64_t nowUs) {
    std::lock_guard<std::mutex> lock(keyboard_mu_);
    if (last_keyboard_packet_us_ != 0 &&
        (!input_target_ready_.load() || !transport_.IsConnected() || suspended_or_locked_.load() ||
         (nowUs > last_keyboard_packet_us_ && nowUs - last_keyboard_packet_us_ >= 2000000ULL))) {
        keyboard_.ReleaseAll();
        last_keyboard_packet_us_ = 0;
    }
    // Also retries a key-up rejected while the desktop or foreground was changing.
    keyboard_.Tick();
}

void TetherEngine::HandleClientDisconnected() {
    peer_audio_opted_in_.store(false);
    peer_audio_control_.store(false);
    pcm_state_dirty_.store(false);
    TXDR_LOG_INFO("iPad stream disconnected.");
    input_target_ready_.store(false);
    desktop_input_paused_.store(false);
    capture_.ClearRemoteMouseActivity();
    capture_.SetCursorMode(0);
    capture_.SetRemoteMouseMode(false);
    input_.SetMouseMode(false);
    input_.ResetActivePointers();
    ReleaseVirtualKeyboard();
    std::lock_guard<std::mutex> lk(tel_mu_);
    telemetry_.connected = false;
    telemetry_.status_text = "Waiting for iPad";
    telemetry_.active_transport = "None";
    wired_decode_recovery_ = {};
    telemetry_.wired_port = 0;
    telemetry_.has_client_stats = false;
    has_client_webrtc_stats_ = false;
    client_webrtc_stats_us_ = 0;
    telemetry_.has_client_cadence = false;
    telemetry_.has_client_output_metadata = false;
    telemetry_.client_output_flags = 0;
    telemetry_.client_output_width = telemetry_.client_output_height = 0;
    telemetry_.negotiated_rate_state = 0;
    telemetry_.negotiated_rate_mbps = 0;
    telemetry_.vdd_problem = 0;
    telemetry_.device_name.clear();
    telemetry_.fps = 0.0f;
    telemetry_.bitrate_mbps = 0.0f;
    telemetry_.rtt_us = 0;
    last_pong_received_us_ = 0;
    telemetry_.tcp_retransmit_ratio_ppm = 0xffffffffu;
    ping_sent_us_.store(0);
}

TetherEngine::SetupResult TetherEngine::StartStreamingPipeline(const AppConfig& cfg, uint32_t bitrateKbps,
                                                               bool reuseDisplay) {
    const bool chooseCurrentPosition = streaming_active_.load() && cfg.display_placement == VirtualDisplayPlacement::Remember &&
                                       last_applied_display_placement_ != VirtualDisplayPlacement::Remember;
    if (chooseCurrentPosition && active_monitor_.found) {
        RECT current{};
        if (vdd_.RefreshVirtualMonitorRect(active_monitor_.device_name, current)) RememberDisplayRect(current);
    }
    StopStreamingPipeline();

    bool physicalMirror = false;
    bool explicitDisplaySelection = false;
    const bool sdrH264 = cfg.codec == VideoCodec::H264;
    std::string selectedId;
    uint16_t outputWidth = cfg.width, outputHeight = cfg.height;
    {
        std::lock_guard<std::mutex> lock(mirror_mu_);
        physicalMirror = physical_mirror_active_;
        explicitDisplaySelection = display_selection_explicit_;
        selectedId = physical_mirror_id_;
        pipeline_selection_version_ = mirror_request_version_;
        if (physicalMirror) {
            outputWidth = mirror_output_width_;
            outputHeight = mirror_output_height_;
            if (sdrH264 && outputWidth && outputHeight && (outputWidth > cfg.width || outputHeight > cfg.height)) {
                const double fit = std::min(static_cast<double>(cfg.width) / outputWidth,
                                            static_cast<double>(cfg.height) / outputHeight);
                outputWidth = static_cast<uint16_t>(outputWidth * fit) & ~1u;
                outputHeight = static_cast<uint16_t>(outputHeight * fit) & ~1u;
            }
        }
    }
    auto displayConfig = cfg;
    if (cfg.wireless_session) displayConfig.refresh_hz = cfg.refresh_hz > 60 ? 120 : 60;
    const bool nativeWebRtcMode = sdrH264 && !physicalMirror && (cfg.width > 1920 || cfg.height > 1080);
    if (sdrH264 && !nativeWebRtcMode) {
        // Keep the virtual display on its supported mode when the relay
        // profile sends a smaller video stream.
        displayConfig.width = 1920;
        displayConfig.height = 1080;
    }
    if (explicitDisplaySelection) displayConfig.mirror_mode = false; // Stream selection never alters physical display topology.
    active_monitor_ = reuseDisplay ? vdd_.FindVirtualMonitor() : MonitorTargetInfo{};
    if (active_monitor_.found && !displayConfig.mirror_mode &&
        (active_monitor_.width != displayConfig.width || active_monitor_.height != displayConfig.height ||
         active_monitor_.refresh_hz != displayConfig.refresh_hz)) {
        active_monitor_ = {};
    }
    if (!active_monitor_.found && cfg.auto_vdd_manage) {
        bool activated = vdd_.ActivateVirtualDisplay(displayConfig, active_monitor_);
        if (!activated && nativeWebRtcMode) {
            TXDR_LOG_WARN("Native WebRTC display mode unavailable; retrying at 1920x1080.");
            displayConfig.width = outputWidth = 1920;
            displayConfig.height = outputHeight = 1080;
            activated = vdd_.ActivateVirtualDisplay(displayConfig, active_monitor_);
        }
        if (!activated) {
            input_target_ready_.store(false);
            input_.ResetActivePointers();
            TXDR_LOG_ERR("Failed to locate/activate display target.");
            return SetupResult::Display;
        }
    } else if (!active_monitor_.found) {
        active_monitor_ = vdd_.FindVirtualMonitor();
        if (!active_monitor_.found) {
            input_target_ready_.store(false);
            input_.ResetActivePointers();
            TXDR_LOG_ERR("No active TetherXDR virtual monitor.");
            return SetupResult::Display;
        }
    }

    last_applied_display_placement_ = cfg.display_placement;
    if (!displayConfig.mirror_mode && !physicalMirror) ApplyPreferredDisplayPlacement(cfg.display_placement);
    capture_monitor_ = active_monitor_;
    if (physicalMirror) {
        const auto targets = EnumeratePhysicalDisplays();
        const auto selected = std::find_if(targets.begin(), targets.end(), [&](const PhysicalDisplayRecord& item) {
            return selectedId == item.wire.id;
        });
        if (selected == targets.end()) {
            TXDR_LOG_WARN("Selected physical display disappeared before capture setup.");
            return SetupResult::Display;
        }
        capture_monitor_ = selected->monitor;
    }
    input_.SetTargetMonitorRect(capture_monitor_.desktop_rect);
    // Keep an established input target usable while only video capture or encoding recovers.
    input_target_ready_.store(transport_.IsConnected());

    bool dual444 = (cfg.chroma_mode == ChromaMode::DualHw444BaseY);
    if (!capture_.Initialize(capture_monitor_.device_name, outputWidth, outputHeight, dual444, cfg.color_space,
                             sdrH264, sdrH264 && cfg.web_rtc_color_quality >= 2)) {
        TXDR_LOG_ERR("DxgiCapture::Initialize failed.");
        return SetupResult::Capture;
    }

    const bool fastWirelessPreset = cfg.wireless_session && !sdrH264 && cfg.refresh_hz >= 90;
    if (!encoder_.Initialize(capture_.GetDevice(), outputWidth, outputHeight, cfg.refresh_hz,
                             bitrateKbps, dual444, sdrH264, fastWirelessPreset, cfg.web_rtc_color_quality)) {
        TXDR_LOG_ERR("NVENC initialization failed: " + encoder_.LastError());
        capture_.Shutdown();
        return SetupResult::Encoder;
    }
    if (fastWirelessPreset) TXDR_LOG_INFO("High-refresh wireless video uses the NVENC P2 preset.");

    {
        std::lock_guard<std::mutex> lk(tel_mu_);
        telemetry_.vdd_active = true;
        telemetry_.vdd_installed = vdd_.IsDriverInstalled();
        telemetry_.active_width = outputWidth;
        telemetry_.active_height = outputHeight;
        telemetry_.active_hz = cfg.refresh_hz;
        telemetry_.active_codec = static_cast<uint8_t>(cfg.codec);
        telemetry_.active_color_space = static_cast<uint8_t>(cfg.color_space);
        telemetry_.active_chroma_mode = static_cast<uint8_t>(cfg.chroma_mode);
    }

    streaming_active_.store(true);
    idr_requested_.store(true);
    TXDR_LOG_INFO("Streaming pipeline live (" + std::to_string(outputWidth) + "x" +
                  std::to_string(outputHeight) + "@" + std::to_string(cfg.refresh_hz) +
                  "Hz, Dual444=" + (dual444 ? "ON" : "OFF") + ")");
    return SetupResult::Ready;
}

void TetherEngine::RememberDisplayRect(const RECT& rect) {
    if (remembered_display_rect_ && EqualRect(&*remembered_display_rect_, &rect)) return;
    remembered_display_rect_ = rect;
    if (RegSetKeyValueW(HKEY_CURRENT_USER, kUserDisplaySettings, L"DisplayRect", REG_BINARY,
                        &rect, sizeof(rect)) != ERROR_SUCCESS)
        TXDR_LOG_WARN("Could not save the virtual display coordinates.");
}

DisplayTargetStatusPayload TetherEngine::SnapshotDisplayStatus(uint32_t requestId, uint8_t state) {
    const auto cfg = GetConfig();
    DisplayTargetStatusPayload payload{};
    payload.request_id = requestId;
    payload.status = state;
    std::lock_guard<std::mutex> lock(mirror_mu_);
    if (applied_physical_mirror_active_) {
        std::copy_n(applied_physical_mirror_id_.c_str(),
                    std::min(applied_physical_mirror_id_.size(), sizeof(payload.active_id) - 1), payload.active_id);
        payload.source_width = static_cast<uint16_t>(applied_capture_monitor_.width);
        payload.source_height = static_cast<uint16_t>(applied_capture_monitor_.height);
        payload.output_width = applied_output_width_;
        payload.output_height = applied_output_height_;
        payload.scale = applied_scale_;
    } else {
        payload.source_width = applied_capture_monitor_.found ? static_cast<uint16_t>(applied_capture_monitor_.width) :
                               cfg.width;
        payload.source_height = applied_capture_monitor_.found ? static_cast<uint16_t>(applied_capture_monitor_.height) :
                                cfg.height;
        payload.output_width = applied_output_width_ ? applied_output_width_ : cfg.width;
        payload.output_height = applied_output_height_ ? applied_output_height_ : cfg.height;
        payload.scale = 100;
    }
    return payload;
}

void TetherEngine::ApplyPreferredDisplayPlacement(VirtualDisplayPlacement placement) {
    if (!active_monitor_.found || placement == VirtualDisplayPlacement::WindowsManaged) return;
    if (placement == VirtualDisplayPlacement::Remember && !remembered_display_rect_) {
        RememberDisplayRect(active_monitor_.desktop_rect);
        return;
    }
    POINT position{};
    if (remembered_display_rect_) {
        const auto& rect = *remembered_display_rect_;
        position = {rect.left, rect.top};
        // Keep the adjacent edge attached when the virtual display changes resolution.
        const int64_t left = static_cast<int64_t>(rect.right) - active_monitor_.width;
        const int64_t top = static_cast<int64_t>(rect.bottom) - active_monitor_.height;
        if (rect.right <= 0 && rect.left < 0 && left >= std::numeric_limits<LONG>::min()) position.x = static_cast<LONG>(left);
        if (rect.bottom <= 0 && rect.top < 0 && top >= std::numeric_limits<LONG>::min()) position.y = static_cast<LONG>(top);
    }
    RECT actual{};
    if (vdd_.ApplyVirtualDisplayPlacement(placement, active_monitor_.device_name, &position) &&
        vdd_.RefreshVirtualMonitorRect(active_monitor_.device_name, actual)) {
        active_monitor_.desktop_rect = actual;
        if (placement == VirtualDisplayPlacement::Remember) RememberDisplayRect(actual);
    }
}

void TetherEngine::ReconcilePcmAudio() {
    const bool announce = pcm_state_dirty_.exchange(false);
    const bool enabled = host_audio_enabled_.load() && peer_audio_opted_in_.load() &&
                         streaming_active_.load() && !desktop_input_paused_.load() &&
                         transport_.IsConnected() && !transport_.IsWebRtc();
    if (!announce && enabled == audio_.IsRunning()) return;
    if (!enabled && audio_.IsRunning()) audio_.Stop();
    if (peer_audio_control_.load() && transport_.IsConnected()) {
        const uint8_t state = enabled ? 1 : 0;
        transport_.SendPacket(PacketType::AudioPreference, &state, sizeof(state));
    }
    if (enabled && !audio_.IsRunning()) {
        audio_.Start([this](const AudioPacketMeta& meta, const uint8_t* pcm, uint32_t bytes) {
            if (host_audio_enabled_.load() && peer_audio_opted_in_.load() &&
                streaming_active_.load() && !desktop_input_paused_.load() && transport_.IsConnected())
                transport_.SendAudioPacket(meta, pcm, bytes);
        });
    }
}

void TetherEngine::StopStreamingPipeline() {
    streaming_active_.store(false);
    capture_.ClearRemoteMouseActivity();
    audio_.Stop();
    encoder_.Shutdown();
    capture_.Shutdown();
    std::lock_guard<std::mutex> lk(tel_mu_);
    telemetry_.vdd_active = false;
}

void TetherEngine::MainLoop() {
    uint64_t lastProbeUs = 0;
    uint64_t handshakeDeadlineUs = 0;
    uint64_t nextSetupAttemptUs = 0;
    uint64_t lastPingUs = 0;
    uint64_t nextFeedbackLogUs = 0;
    uint64_t previousTcpConnectionMs = 0;
    uint64_t previousTcpBytesOut = 0;
    uint32_t previousTcpBytesRetrans = 0;
    ActiveTransport previousTcpTransport = ActiveTransport::None;
    ActiveTransport previousDiagnosticTransport = ActiveTransport::None;
    bool hasTcpBaseline = false;
    uint64_t lastUsbDiagQueryUs = 0;
    UsbLinkEvidence usbLinkEvidence{};
    bool usbDiagQueried = false;
    uint64_t bytesWindow = 0;
    uint64_t bwWindowStartUs = MonotonicClock::NowMicros();
    const bool tracePerformance = GetEnvironmentVariableW(L"TETHERXDR_PERF_TRACE", nullptr, 0) != 0;
    uint64_t framesWindow = 0, encodeUsWindow = 0, sendUsWindow = 0;
    uint64_t captureCallsWindow = 0, captureFreshWindow = 0, captureTimeoutWindow = 0;
    uint64_t captureAcquireUsWindow = 0, captureAcquireUsMax = 0;
    uint64_t sourceFrameAgeUsWindow = 0, sourceFrameAgeUsMax = 0, sourceFrameAgeSamplesWindow = 0;
    uint64_t lateWakeUsWindow = 0, lateWakeUsMax = 0, skippedSlotsWindow = 0;
    uint64_t monitorRefreshUsWindow = 0, monitorRefreshUsMax = 0;
    uint64_t monitorRefreshCallsWindow = 0, monitorFallbacksWindow = 0;
    DualEncodedResult enc{}; // Reuse bitstream storage across frames.
    CapturedGpuFrame lastFrame{}; // Textures belong to the current capture pipeline.
    AppConfig streamConfig;
    uint32_t streamBitrateKbps = 0;
    uint16_t appliedWiredRequest = 0;
    uint32_t adaptiveBitrateKbps = 0;
    uint32_t adaptiveCapKbps = 0;
    uint64_t cautiousReconnectUntilUs = 0;
    uint16_t adaptiveCapFps = 0;
    uint16_t adaptiveSendFps = 0;
    WebRtcFeedbackController adaptiveRate;
    WebRtcRefresh refresh;
    bool firstFrameSent = false;
    FrameDeadlineWaiter frameWaiter;
    SteadyClock::time_point nextCaptureDeadline{};
    SteadyClock::duration framePeriod{};
    uint64_t lastMonitorRefreshUs = 0;
    uint64_t nextFullMonitorResolveUs = 0;
    uint64_t lastInputValidationUs = 0;

    // The held output stays temporary. Even while paused, the saved Windows
    // boot topology excludes MttVDD, as it does during an active stream.
    int32_t connectedUsbId = 0;
    int32_t retainedUsbId = 0;
    bool displayHeld = false;
    bool backgroundPause = false;
    uint64_t displayReleaseUs = 0;
    const auto heldStatus = [&] {
        return backgroundPause ? "iPad background pause" : "Reconnecting iPad";
    };
    const auto releaseDisplay = [&] {
        vdd_.DeactivateVirtualDisplay();
        displayHeld = false;
        backgroundPause = false;
        retainedUsbId = 0;
        displayReleaseUs = 0;
        std::lock_guard<std::mutex> lk(tel_mu_);
        telemetry_.vdd_active = false;
    };
    const auto resetDisplaySelection = [&] {
        std::lock_guard<std::mutex> lock(mirror_mu_);
        physical_mirror_active_ = false;
        display_selection_explicit_ = false;
        physical_mirror_id_.clear();
        mirror_output_width_ = mirror_output_height_ = mirror_scale_ = 0;
        mirror_switch_pending_ = false;
        applied_physical_mirror_active_ = false;
        applied_physical_mirror_id_.clear();
        applied_output_width_ = applied_output_height_ = 0;
        applied_scale_ = 100;
    };

    uint64_t nextTouchKeepAliveUs = 0;
    uint64_t nextDesktopCheckUs = 0;
    uint64_t nextStateRetryUs = 0;
    uint64_t nextDesktopSyncUs = 0;
    WebRtcStillRefresh stillRefresh;
    WebRtcDetailPass detailPass;
    bool appDesktopActive = true;
    bool desktopPauseSent = false;
    UsbStreamingActivity usbActivity;
    while (running_.load()) {
        const bool hostDisconnect = host_disconnect_requested_.exchange(false);
        const bool forcedReconnect = reconnect_requested_.exchange(false);
        usbActivity.Update(!hostDisconnect && !forcedReconnect && streaming_active_.load() &&
            transport_.IsConnected() && transport_.ActiveType() == ActiveTransport::Usb &&
            appDesktopActive && !suspended_or_locked_.load() && !client_backgrounded_.load());
        if (hostDisconnect) {
            // Finish the user's explicit request on the engine thread: stop media and
            // input first, then remove only the TetherXDR output via VddManager.
            input_target_ready_.store(false);
            input_.ResetActivePointers();
            ReleaseVirtualKeyboard();
            lastFrame = {};
            StopStreamingPipeline();
            resetDisplaySelection();
            const bool restored = vdd_.DeactivateVirtualDisplay();
            const bool removed = vdd_.EnsureVirtualDisplayDetached() && restored;
            displayHeld = false;
            backgroundPause = false;
            connectedUsbId = retainedUsbId = 0;
            displayReleaseUs = 0;
            const HostDisconnectAckPayload ack{static_cast<uint16_t>(removed ? 0 : 1), 0};
            transport_.SendPacket(PacketType::HostDisconnectAck, &ack, sizeof(ack));
            transport_.Disconnect();
            client_backgrounded_.store(false);
            HandleClientDisconnected();
            hello_received_.store(false);
            nextSetupAttemptUs = 0;
            TXDR_LOG_INFO(removed ? "Explicit iPad disconnect completed; MttVDD output removed/restored."
                                  : "Explicit iPad disconnect completed with MttVDD teardown failure.");
            continue;
        }
        const uint64_t pollTimeUs = MonotonicClock::NowMicros();
        if (appDesktopActive) PumpVirtualKeyboard(pollTimeUs);
        // Retry rejected releases even after the receiver or capture pipeline stops.
        if (appDesktopActive && !suspended_or_locked_.load() && pollTimeUs - lastInputValidationUs >= 50000ULL) {
            lastInputValidationUs = pollTimeUs;
            input_.ValidateActiveInputTarget();
        }
        if (pollTimeUs >= nextTouchKeepAliveUs && transport_.IsWebRtc() && input_target_ready_.load() &&
            transport_.IsConnected() && !suspended_or_locked_.load() && !desktop_input_paused_.load()) {
            nextTouchKeepAliveUs = pollTimeUs + 60'000;
            input_.KeepTouchAlive();
        }
        if (displayHeld && (forcedReconnect || (displayReleaseUs != 0 && pollTimeUs >= displayReleaseUs))) {
            releaseDisplay();
        }
        if (forcedReconnect || !transport_.IsConnected() || client_backgrounded_.load()) {
            if (!forcedReconnect && !client_backgrounded_.load() && streaming_active_.load() &&
                transport_.IsWebRtc() && !transport_.WebRtcOnLink())
                cautiousReconnectUntilUs = pollTimeUs + 90000000ULL;
            nextDesktopCheckUs = 0;
            appDesktopActive = true;
            desktopPauseSent = false;
            desktop_input_paused_.store(false);
            transport_.Disconnect(); // Join the receiver before consuming its last lifecycle packet.
            const bool backgrounded = client_backgrounded_.exchange(false);
            if (!backgrounded) resetDisplaySelection();
            if (streaming_active_.load() || nextSetupAttemptUs != 0) {
                const bool wasStreaming = streaming_active_.load();
                nextSetupAttemptUs = 0;
                lastFrame = {};
                StopStreamingPipeline();
                HandleClientDisconnected();
                if (wasStreaming && !forcedReconnect && (backgrounded || connectedUsbId != 0)) {
                    displayHeld = true;
                    backgroundPause = backgrounded;
                    retainedUsbId = connectedUsbId;
                    // The same USB device is observable during suspend. A network
                    // peer only gets a finite lease after its background notification.
                    displayReleaseUs = backgrounded && retainedUsbId != 0 ? 0
                        : pollTimeUs + (backgrounded ? 60000000ULL : 8000000ULL);
                    {
                        std::lock_guard<std::mutex> lk(tel_mu_);
                        telemetry_.vdd_active = true;
                        telemetry_.status_text = heldStatus();
                    }
                    TXDR_LOG_INFO(backgrounded ? "iPad backgrounded; keeping its virtual display temporarily."
                                               : "USB stream interrupted; keeping its virtual display for recovery.");
                } else {
                    releaseDisplay();
                }
            }
            if (pollTimeUs - lastProbeUs >= 500000ULL) {
                lastProbeUs = pollTimeUs;
                const AppConfig cfg = GetConfig();
                if (!displayHeld && cfg.auto_vdd_manage) vdd_.EnsureVirtualDisplayDetached();
                const bool muxOk = UsbMuxClient::IsServiceAvailable();
                const bool vddOk = vdd_.IsDriverInstalled();
                {
                    std::lock_guard<std::mutex> lk(tel_mu_);
                    telemetry_.usbmux_available = muxOk;
                    telemetry_.vdd_installed = vddOk;
                }

                {
                    std::lock_guard<std::mutex> lk(cfg_mu_);
                    wireless_profile_ = {};
                    web_rtc_quality_ = {};
                    session_native_width_ = 0;
                    session_native_height_ = 0;
                }
                std::string activeTx;
                hello_received_.store(false);
                wired_bitrate_mbps_.store(0);
                input_target_ready_.store(false);
                bool usbDevicePresent = false;
                const bool connected = transport_.Connect(cfg, activeTx, &usbDevicePresent, &connectedUsbId,
                                                          retainedUsbId);
                if (displayHeld && retainedUsbId != 0 && !usbDevicePresent) releaseDisplay();
                if (connected) {
                    adaptiveBitrateKbps = adaptiveCapKbps = adaptiveCapFps = 0;
                    display_state_retry_.store(true);
                    nextSetupAttemptUs = 0;
                    hasTcpBaseline = false;
                    usbDiagQueried = false;
                    usbLinkEvidence = {};
                    handshakeDeadlineUs = MonotonicClock::NowMicros() + 3000000ULL;
                    std::lock_guard<std::mutex> lk(tel_mu_);
                    telemetry_.active_transport = activeTx;
                    telemetry_.wired_port = transport_.ActivePort();
                    telemetry_.status_text = displayHeld ? heldStatus() : "Waiting for iPad handshake";
                } else {
                    std::lock_guard<std::mutex> lk(tel_mu_);
                    telemetry_.wired_port = 0;
                    telemetry_.status_text = displayHeld ? heldStatus() : usbDevicePresent ? "USB device present"
                        : !cfg.wireless_pairing_key.empty() ? "Waiting for USB or wireless iPad" : "Waiting for iPad";
                }
            }
            Sleep(50);
            continue;
        }

        if (!hello_received_.load()) {
            if (MonotonicClock::NowMicros() >= handshakeDeadlineUs) {
                TXDR_LOG_WARN("No TXDR protocol handshake from the connected peer.");
                transport_.Disconnect();
                HandleClientDisconnected();
            } else {
                Sleep(10);
            }
            continue;
        }

        if (!suspended_or_locked_.load() && pollTimeUs >= nextDesktopCheckUs) {
            nextDesktopCheckUs = pollTimeUs + 125'000;
            const bool wasAppDesktopActive = appDesktopActive;
            appDesktopActive = IsAppDesktopActive();
            if (!appDesktopActive && !desktop_input_paused_.exchange(true)) {
                capture_.ClearRemoteMouseActivity();
                input_.ResetActivePointers();
                ReleaseVirtualKeyboard();
                ReconcilePcmAudio();
                reconfig_requested_.store(true);
                TXDR_LOG_INFO("Windows switched away from the app desktop; pausing remote capture and input.");
            } else if (appDesktopActive && !wasAppDesktopActive) {
                // Release any OS-side input that could not be cancelled during the switch.
                input_.ResetActivePointers();
                ReleaseVirtualKeyboard();
                reconfig_requested_.store(true);
            }
            if (!appDesktopActive && !desktopPauseSent) {
                const uint8_t paused = 1;
                desktopPauseSent = transport_.SendPacket(PacketType::DesktopCapturePaused, &paused, sizeof(paused));
            }
        }
        // A failed unlock notification leaves the existing iPad app gating
        // both mouse and keyboard. Retry the current state, never a stale unlock.
        if (pollTimeUs >= nextStateRetryUs && display_state_retry_.exchange(false)) {
            nextStateRetryUs = pollTimeUs + 250000;
            const bool locked = suspended_or_locked_.load();
            DisplayStatePayload state{};
            state.state = static_cast<uint8_t>(locked ? DisplayPowerState::PcLockedOrSleep : DisplayPowerState::Active);
            if (!transport_.SendPacket(PacketType::DisplayState, &state, sizeof(state)) ||
                locked != suspended_or_locked_.load())
                display_state_retry_.store(true);
        }
        if (!appDesktopActive || suspended_or_locked_.load()) {
            if (pollTimeUs - lastPingUs >= 500'000) {
                lastPingUs = pollTimeUs;
                ping_sent_us_.store(pollTimeUs);
                transport_.SendPing(pollTimeUs);
            }
            Sleep(50);
            continue;
        }

        const bool settingsChanged = reconfig_requested_.exchange(false);
        if (!settingsChanged && !streaming_active_.load() && MonotonicClock::NowMicros() < nextSetupAttemptUs) {
            Sleep(50);
            continue;
        }
        if (settingsChanged || !streaming_active_.load()) {
            lastFrame = {};
            stillRefresh = {};
            detailPass = {};
            firstFrameSent = false;
            bytesWindow = framesWindow = encodeUsWindow = sendUsWindow = 0;
            bwWindowStartUs = MonotonicClock::NowMicros();
            streamConfig = GetConfig();
            streamConfig.wireless_session = transport_.IsWireless();
            const bool webRtc = transport_.IsWebRtc();
            if (streamConfig.wireless_session && !webRtc) {
                std::lock_guard<std::mutex> lk(cfg_mu_);
                streamConfig.width = wireless_profile_.width;
                streamConfig.height = wireless_profile_.height;
                streamConfig.refresh_hz = wireless_profile_.fps;
                streamConfig.bitrate_mbps = wireless_profile_.bitrate_mbps;
                streamConfig.chroma_mode = ChromaMode::Yuv420;
                streamConfig.color_space = ColorSpace::SrgbRec709;
                // Avoid forcing the physical display's mirror timing on a wireless profile.
                streamConfig.mirror_mode = false;
            }
            streamBitrateKbps = streamConfig.bitrate_mbps * 1000u;
            if (webRtc) {
                const bool direct = transport_.ActiveType() == ActiveTransport::WebRtcDirect;
                WebRtcQualityPayload quality;
                {
                    std::lock_guard<std::mutex> lk(cfg_mu_);
                    quality = web_rtc_quality_;
                }
                const auto profile = SelectWebRtcProfile(quality, direct,
                    !direct && !streamConfig.webrtc.bind_ipv4.empty(), transport_.SupportsHighRateWebRtcVideo());
                streamConfig.width = profile.width;
                streamConfig.height = profile.height;
                streamConfig.refresh_hz = profile.fps;
                streamConfig.web_rtc_color_quality = profile.color;
                streamBitrateKbps = WebRtcStartKbps(profile, direct, transport_.WebRtcOnLink(), adaptiveBitrateKbps);
                if (!adaptiveBitrateKbps && !transport_.WebRtcOnLink() &&
                    MonotonicClock::NowMicros() < cautiousReconnectUntilUs) {
                    streamBitrateKbps = std::min(streamBitrateKbps, 1500u);
                    TXDR_LOG_INFO("WebRTC restarting with a reduced budget after an interrupted remote session.");
                }
                const auto bitrateCap = profile.cap_kbps;
                refresh = {};
                streamConfig.codec = VideoCodec::H264;
                streamConfig.chroma_mode = ChromaMode::Yuv420;
                streamConfig.color_space = ColorSpace::SrgbRec709;
                streamConfig.mirror_mode = false;
                streamConfig.audio_enabled = false;
                const char* colorProfileName = streamConfig.web_rtc_color_quality >= 2 ? "Max detail" :
                    streamConfig.web_rtc_color_quality == 1 ? "Detail" : "Balanced";
                TXDR_LOG_INFO(std::string("WebRTC color profile: ") + colorProfileName +
                              ", initial video bitrate " + std::to_string(streamBitrateKbps) +
                              " kb/s, cap " + std::to_string(bitrateCap) + " kb/s.");
                // A monitor switch restarts NVENC on the same connection.
                // Do not discard the path's loss history or reset its send rate.
                if (adaptiveCapKbps != bitrateCap || adaptiveCapFps != streamConfig.refresh_hz) {
                    adaptiveCapKbps = bitrateCap;
                    adaptiveCapFps = streamConfig.refresh_hz;
                    adaptiveRate.Reset(streamBitrateKbps, bitrateCap, streamConfig.refresh_hz);
                    adaptiveSendFps = streamConfig.refresh_hz;
                }
                adaptiveBitrateKbps = streamBitrateKbps;
            } else {
                adaptiveBitrateKbps = 0;
                adaptiveSendFps = 0;
            }
            const auto& cfg = streamConfig;
            const uint16_t targetFps = std::max<uint16_t>(1, webRtc ? adaptiveSendFps : cfg.refresh_hz);
            framePeriod = std::chrono::ceil<SteadyClock::duration>(
                std::chrono::duration<double>(1.0 / targetFps));
            const bool recoveringDesktop = desktop_input_paused_.load();
            const bool reuseDisplay = recoveringDesktop || (displayHeld && !settingsChanged) ||
                                      (cfg.wireless_session && streaming_active_.load());
            const auto setup = StartStreamingPipeline(cfg, streamBitrateKbps, reuseDisplay);
            if (setup != SetupResult::Ready) {
                uint32_t failedRequestId = 0;
                bool hadDisplaySwitch = false;
                bool newerSelectionArrived = false;
                {
                    std::lock_guard<std::mutex> lock(mirror_mu_);
                    newerSelectionArrived = mirror_request_version_ != pipeline_selection_version_;
                    if (mirror_switch_pending_) {
                        if (!newerSelectionArrived) {
                            failedRequestId = mirror_request_id_;
                            hadDisplaySwitch = true;
                            physical_mirror_active_ = applied_physical_mirror_active_;
                            physical_mirror_id_ = applied_physical_mirror_id_;
                            mirror_output_width_ = applied_output_width_;
                            mirror_output_height_ = applied_output_height_;
                            mirror_scale_ = applied_scale_;
                            mirror_switch_pending_ = false;
                        }
                    }
                }
                if (hadDisplaySwitch) {
                    const auto failedSwitch = SnapshotDisplayStatus(failedRequestId, 2);
                    transport_.SendPacket(PacketType::DisplayTargetStatus, &failedSwitch, sizeof(failedSwitch));
                }
                // The iPad is already reachable. Keep its session while the display driver recovers.
                StopStreamingPipeline();
                if (!recoveringDesktop || setup == SetupResult::Display) releaseDisplay();
                std::wstring instance;
                DWORD problem = 0;
                const bool installed = vdd_.GetDriverDeviceInfo(instance, problem);
                const SetupStatusPayload status{static_cast<uint32_t>(setup), installed ? problem : 0};
                transport_.SendPacket(PacketType::SetupStatus, &status, sizeof(status));
                {
                    std::lock_guard<std::mutex> lk(tel_mu_);
                    telemetry_.connected = false;
                    telemetry_.vdd_installed = installed;
                    telemetry_.vdd_problem = installed ? problem : 0;
                    telemetry_.status_text = setup == SetupResult::Display ? "Display setup failed" :
                                             setup == SetupResult::Capture ? "Capture setup failed" : "Encoder setup failed";
                }
                if (newerSelectionArrived) {
                    reconfig_requested_.store(true);
                    nextSetupAttemptUs = MonotonicClock::NowMicros();
                } else {
                    nextSetupAttemptUs = MonotonicClock::NowMicros() + 3000000ULL;
                }
                continue;
            }
            if (displayHeld) {
                displayHeld = false;
                backgroundPause = false;
                retainedUsbId = 0;
                displayReleaseUs = 0;
                TXDR_LOG_INFO("iPad resumed on its retained virtual display.");
            }
            uint32_t displayRequestId = 0;
            bool staleSelectionSetup = false;
            {
                std::lock_guard<std::mutex> lock(mirror_mu_);
                staleSelectionSetup = mirror_request_version_ != pipeline_selection_version_;
                if (!staleSelectionSetup) {
                    displayRequestId = mirror_switch_pending_ ? mirror_request_id_ : 0;
                    applied_physical_mirror_active_ = physical_mirror_active_;
                    applied_physical_mirror_id_ = physical_mirror_id_;
                    applied_capture_monitor_ = capture_monitor_;
                    applied_output_width_ = capture_.GetOutWidth();
                    applied_output_height_ = capture_.GetOutHeight();
                    applied_scale_ = physical_mirror_active_ ? mirror_scale_ : 100;
                    mirror_switch_pending_ = false;
                }
            }
            if (staleSelectionSetup) {
                // A SelectDisplayTarget arrived after capture setup took its snapshot.
                // Rebuild before acknowledging the setup or emitting any frames.
                reconfig_requested_.store(true);
                continue;
            }
            // Start with the known-good host configuration. Reapply the session
            // override on the frame thread after any display/pipeline rebuild.
            appliedWiredRequest = 0;
            if (!webRtc) {
                streamBitrateKbps = encoder_.BitrateKbps();
                if (cfg.wireless_session) transport_.SetWirelessTcpBitrate(cfg.bitrate_mbps);
            }
            HelloAckPayload ack{};
            ack.stream_width = capture_.GetOutWidth();
            ack.stream_height = capture_.GetOutHeight();
            ack.refresh_hz = cfg.refresh_hz;
            ack.codec = static_cast<uint8_t>(cfg.codec);
            ack.chroma_mode = static_cast<uint8_t>(cfg.chroma_mode);
            ack.color_space = static_cast<uint8_t>(cfg.color_space);
            ack.audio_enabled = !transport_.IsWebRtc() && host_audio_enabled_.load() && peer_audio_opted_in_.load() ? 1 : 0;
            ack.target_bitrate_kbps = streamBitrateKbps;
            ack.host_time_us = MonotonicClock::NowMicros();
            {
                std::lock_guard<std::mutex> lk(tel_mu_);
                ack.transport_active = static_cast<uint8_t>(transport_.ActiveType());
                telemetry_.vdd_problem = 0;
                telemetry_.connected = true;
                telemetry_.status_text = "Connected (" + telemetry_.active_transport + ")";
            }
            ack.reserved0 = kHelloAckFlagHostDisconnect | kHelloAckFlagVirtualKeyboard |
                            kHelloAckFlagDisplayTargets | kHelloAckFlagInputText;
            ack.reserved0 |= kHelloAckFlagMouse | kHelloAckFlagMouseButtonOnly | kHelloAckFlagMouseSideButtons;
            if (!transport_.IsWebRtc()) ack.reserved0 |= kHelloAckFlagPcmPreference;
            const auto currentDisplay = SnapshotDisplayStatus(displayRequestId);
            if (!transport_.SendPacket(PacketType::HelloAck, &ack, sizeof(ack), kHelloAckHeaderFlagMouseRelative | kHelloAckHeaderFlagMouseMode | kHelloAckHeaderFlagMouseRecenter | kHelloAckHeaderFlagCursorPresentation |
                                       (cfg.wireless_session ? 0u : kHelloAckHeaderFlagWiredBitrate))) {
                transport_.Disconnect();
                HandleClientDisconnected();
                continue;
            }
            transport_.SendPacket(PacketType::DisplayTargetStatus, &currentDisplay, sizeof(currentDisplay));
            // Adapter/display startup can take seconds. Count only live frames.
            nextCaptureDeadline = SteadyClock::now();
            bwWindowStartUs = MonotonicClock::NowMicros();
            captureCallsWindow = captureFreshWindow = captureTimeoutWindow = 0;
            captureAcquireUsWindow = captureAcquireUsMax = 0;
            sourceFrameAgeUsWindow = sourceFrameAgeUsMax = sourceFrameAgeSamplesWindow = 0;
            lateWakeUsWindow = lateWakeUsMax = skippedSlotsWindow = 0;
            monitorRefreshUsWindow = monitorRefreshUsMax = monitorRefreshCallsWindow = monitorFallbacksWindow = 0;
        }

        if (!streamConfig.wireless_session) {
            // Consume only the latest slider value between frames, never in the
            // receiver callback. A rejected rate must not trigger a retry every frame.
            const auto requested = wired_bitrate_mbps_.load();
            if (requested != appliedWiredRequest) {
                appliedWiredRequest = requested;
                const auto kbps = (requested ? requested : streamConfig.bitrate_mbps) * 1000u;
                if (!encoder_.SetBitrateKbps(kbps)) {
                    TXDR_LOG_WARN("Wired NVENC bitrate change rejected: " + encoder_.LastError());
                }
                streamBitrateKbps = encoder_.BitrateKbps();
                TXDR_LOG_INFO("Wired video requested_kbps=" + std::to_string(kbps) +
                              " target_kbps=" + std::to_string(streamBitrateKbps));
            }
        }
        ReconcilePcmAudio();
        uint64_t nowUs = MonotonicClock::NowMicros();
        // Retry resume even on a static desktop. There may be no second
        // video frame after the first recovered frame was delivered.
        if (firstFrameSent && desktop_input_paused_.load() && nowUs >= nextStateRetryUs) {
            nextStateRetryUs = nowUs + 250000;
            const uint8_t paused = 0;
            if (!desktopPauseSent || transport_.SendPacket(PacketType::DesktopCapturePaused, &paused, sizeof(paused))) {
                desktopPauseSent = false;
                desktop_input_paused_.store(false);
                TXDR_LOG_INFO("Windows desktop capture recovered; remote input resumed on the same connection.");
            }
        }
        // Reliable delivery does not imply the foreground UI consumed a
        // resume while switching scenes. Reassert only after capture recovered.
        if (firstFrameSent && appDesktopActive && !desktop_input_paused_.load() &&
            !suspended_or_locked_.load() && nowUs >= nextDesktopSyncUs) {
            const uint8_t resumed = 0;
            nextDesktopSyncUs = nowUs + 3000000ULL;
            transport_.SendPacket(PacketType::DesktopCapturePaused, &resumed, sizeof(resumed));
        }
        // Windows can move the virtual display to any side of the physical desktop.
        // Refresh its desktop-space origin periodically so normalized Pencil/touch
        // coordinates follow the current layout without restarting capture.
        if (nowUs - lastMonitorRefreshUs >= 250000ULL) {
            lastMonitorRefreshUs = nowUs;
            const bool topologyChanged = display_topology_changed_.exchange(false);
            bool physicalMirror = false;
            std::wstring physicalDevice;
            {
                std::lock_guard<std::mutex> lock(mirror_mu_);
                physicalMirror = physical_mirror_active_;
                physicalDevice = capture_monitor_.device_name;
            }
            if (physicalMirror) {
                MonitorTargetInfo updated{};
                if (!FindLiveMonitorByDevice(physicalDevice, updated)) {
                    DisplayTargetStatusPayload status{};
                    status.status = 2;
                    {
                        std::lock_guard<std::mutex> lock(mirror_mu_);
                        physical_mirror_active_ = false;
                        physical_mirror_id_.clear();
                        mirror_switch_pending_ = false;
                        applied_physical_mirror_active_ = false;
                        applied_physical_mirror_id_.clear();
                        applied_capture_monitor_ = active_monitor_;
                        applied_output_width_ = applied_output_height_ = 0;
                        applied_scale_ = 100;
                        ++mirror_request_version_;
                        status.source_width = static_cast<uint16_t>(active_monitor_.width);
                        status.source_height = static_cast<uint16_t>(active_monitor_.height);
                    }
                    const auto config = GetConfig();
                    status.output_width = config.width;
                    status.output_height = config.height;
                    status.scale = 100;
                    transport_.SendPacket(PacketType::DisplayTargetStatus, &status, sizeof(status));
                    TXDR_LOG_WARN("Selected physical display disconnected; falling back to the XDR virtual display.");
                    reconfig_requested_.store(true);
                    continue;
                }
                const bool sizeChanged = updated.width != capture_monitor_.width || updated.height != capture_monitor_.height;
                const bool positionChanged = !EqualRect(&updated.desktop_rect, &capture_monitor_.desktop_rect);
                if (sizeChanged) {
                    DisplayTargetStatusPayload status{};
                    status.status = 2;
                    {
                        std::lock_guard<std::mutex> lock(mirror_mu_);
                        physical_mirror_active_ = false;
                        physical_mirror_id_.clear();
                        mirror_switch_pending_ = false;
                        applied_physical_mirror_active_ = false;
                        applied_physical_mirror_id_.clear();
                        applied_capture_monitor_ = active_monitor_;
                        applied_output_width_ = applied_output_height_ = 0;
                        applied_scale_ = 100;
                        ++mirror_request_version_;
                        status.source_width = static_cast<uint16_t>(active_monitor_.width);
                        status.source_height = static_cast<uint16_t>(active_monitor_.height);
                    }
                    const auto config = GetConfig();
                    status.output_width = config.width;
                    status.output_height = config.height;
                    status.scale = 100;
                    transport_.SendPacket(PacketType::DisplayTargetStatus, &status, sizeof(status));
                    TXDR_LOG_WARN("Selected physical display changed mode; returning to XDR virtual display.");
                    reconfig_requested_.store(true);
                    continue;
                }
                capture_monitor_ = updated;
                if (positionChanged) input_.SetTargetMonitorRect(updated.desktop_rect);
            } else {
            const uint64_t refreshStartUs = MonotonicClock::NowMicros();
            MonitorTargetInfo currentMonitor = active_monitor_;
            RECT currentRect{};
            bool currentFound = active_monitor_.found &&
                vdd_.RefreshVirtualMonitorRect(active_monitor_.device_name, currentRect);
            if (currentFound &&
                (currentRect.right - currentRect.left != static_cast<LONG>(active_monitor_.width) ||
                 currentRect.bottom - currentRect.top != static_cast<LONG>(active_monitor_.height))) {
                // A size/mode change needs fresh mode metadata; resolve it through the
                // slower VDD identity path instead of guessing the new refresh rate.
                currentFound = false;
            } else if (currentFound) {
                currentMonitor.desktop_rect = currentRect;
            }
            if (!currentFound && nowUs >= nextFullMonitorResolveUs) {
                // PnP identity discovery is intentionally a recovery path only. The
                // steady-state frame loop uses the cached GDI output identity above.
                nextFullMonitorResolveUs = nowUs + 2000000ULL;
                currentMonitor = vdd_.FindVirtualMonitor();
                currentFound = currentMonitor.found;
                ++monitorFallbacksWindow;
            }
            if (currentFound && currentMonitor.friendly_name.empty())
                currentMonitor.friendly_name = active_monitor_.friendly_name;
            const uint64_t refreshDurationUs = MonotonicClock::NowMicros() - refreshStartUs;
            ++monitorRefreshCallsWindow;
            monitorRefreshUsWindow += refreshDurationUs;
            monitorRefreshUsMax = std::max(monitorRefreshUsMax, refreshDurationUs);
            const bool positionChanged = currentMonitor.found && active_monitor_.found &&
                (currentMonitor.device_name != active_monitor_.device_name ||
                 !EqualRect(&currentMonitor.desktop_rect, &active_monitor_.desktop_rect));
            if (positionChanged) {
                active_monitor_ = currentMonitor;
                if (!streamConfig.mirror_mode && streamConfig.display_placement == VirtualDisplayPlacement::Remember)
                    RememberDisplayRect(currentMonitor.desktop_rect);
            }
            const bool pinDisplay = currentFound && !streamConfig.mirror_mode &&
                streamConfig.display_placement == VirtualDisplayPlacement::LeftOfPrimary && (positionChanged || topologyChanged);
            if (pinDisplay) ApplyPreferredDisplayPlacement(streamConfig.display_placement);
            if (positionChanged || pinDisplay) {
                input_.SetTargetMonitorRect(active_monitor_.desktop_rect);
            }
            }
        }
        if (nowUs - bwWindowStartUs >= 1000000ULL) {
            const double seconds = (nowUs - bwWindowStartUs) / 1000000.0;
            uint32_t retransmitRatioPpm = 0xffffffffu;
            WirelessTcpStats tcpStats{};
            const ActiveTransport tcpTransport = transport_.ActiveType();
            if (tcpTransport != previousDiagnosticTransport) {
                ping_sent_us_.store(0);
                hasTcpBaseline = false;
                std::lock_guard<std::mutex> lk(tel_mu_);
                telemetry_.rtt_us = 0;
                last_pong_received_us_ = 0;
                telemetry_.tcp_retransmit_ratio_ppm = 0xffffffffu;
                previousDiagnosticTransport = tcpTransport;
            }
            if (transport_.QueryWirelessTcpStats(tcpStats)) {
                if (hasTcpBaseline && tcpTransport == previousTcpTransport &&
                    tcpStats.connection_time_ms >= previousTcpConnectionMs &&
                    tcpStats.bytes_out >= previousTcpBytesOut) {
                    const uint64_t sentDelta = tcpStats.bytes_out - previousTcpBytesOut;
                    const uint32_t retransDelta = tcpStats.bytes_retrans - previousTcpBytesRetrans;
                    if (sentDelta != 0) {
                        const long double ratio = static_cast<long double>(retransDelta) * 1000000.0L /
                                                  static_cast<long double>(sentDelta);
                        retransmitRatioPpm = static_cast<uint32_t>(std::min<long double>(ratio, 1000000.0L));
                    }
                }
                hasTcpBaseline = true;
                previousTcpTransport = tcpTransport;
                previousTcpConnectionMs = tcpStats.connection_time_ms;
                previousTcpBytesOut = tcpStats.bytes_out;
                previousTcpBytesRetrans = tcpStats.bytes_retrans;
            } else {
                hasTcpBaseline = false;
                previousTcpTransport = ActiveTransport::None;
            }
            LinkDiagnosticsPayload diagnostic{};
            diagnostic.transport_active = static_cast<uint8_t>(transport_.ActiveType());
            // USB speed is negotiated at enumeration. Avoid walking the PnP
            // tree every five seconds on the frame thread once it is known.
            if (diagnostic.transport_active == 1 &&
                (!usbDiagQueried || (!usbLinkEvidence.rateState && nowUs - lastUsbDiagQueryUs >= 5000000ULL))) {
                usbLinkEvidence = QuerySingleIosUsbLinkEvidence();
                usbDiagQueried = true;
                lastUsbDiagQueryUs = nowUs;
            }
            if (diagnostic.transport_active == 2) {
                uint32_t nicRateMbps = 0;
                if (QueryNicLinkRate(transport_.ActiveNicIndex(), nicRateMbps)) {
                    diagnostic.negotiated_rate_state = 1;
                    diagnostic.link_rate_mbps = nicRateMbps;
                }
            } else if (diagnostic.transport_active == 1) {
                diagnostic.negotiated_rate_state = usbLinkEvidence.rateState;
                diagnostic.link_rate_mbps = usbLinkEvidence.rateMbps;
            }
            diagnostic.physical_capability_known = 0; // The cable itself is not identified or tested.
            diagnostic.codec = static_cast<uint8_t>(streamConfig.codec);
            diagnostic.stream_width = capture_.GetOutWidth();
            diagnostic.stream_height = capture_.GetOutHeight();
            diagnostic.refresh_hz = streamConfig.refresh_hz;
            diagnostic.color_space = static_cast<uint8_t>(streamConfig.color_space);
            diagnostic.chroma_mode = static_cast<uint8_t>(streamConfig.chroma_mode);
            diagnostic.target_bitrate_kbps = transport_.IsWebRtc() ? adaptiveBitrateKbps : streamBitrateKbps;
            diagnostic.measured_payload_kbps = static_cast<uint32_t>(bytesWindow * 8.0 / (seconds * 1000.0));
            diagnostic.host_output_fps = static_cast<float>(framesWindow / seconds);
            decltype(telemetry_) traceTelemetry{};
            {
                std::unique_lock<std::mutex> lk(tel_mu_);
                if (transport_.IsWebRtc()) {
                    const uint32_t hostPayloadKbps = static_cast<uint32_t>(bytesWindow * 8.0 / (seconds * 1000.0));
                    const auto decision = adaptiveRate.Update(MonotonicClock::NowMicros(), {
                        adaptiveBitrateKbps, hostPayloadKbps,
                        has_client_webrtc_stats_ ? &client_webrtc_stats_ : nullptr, client_webrtc_stats_us_,
                        telemetry_.rtt_us, last_pong_received_us_,
                        telemetry_.has_client_decode_queue_wait ? telemetry_.client_decode_queue_wait_us : 0u,
                        static_cast<uint32_t>(diagnostic.host_output_fps + 0.5f), streamConfig.refresh_hz
                    });
                    const bool haveStats = has_client_webrtc_stats_;
                    const auto net = client_webrtc_stats_;
                    const auto pingUs = telemetry_.rtt_us;
                    const auto decodeQueueUs = telemetry_.has_client_decode_queue_wait ? telemetry_.client_decode_queue_wait_us : 0u;
                    if (haveStats) refresh.Observe(MonotonicClock::NowMicros(), client_webrtc_stats_us_, net.video_loss_ppm);
                    const auto detailNow = MonotonicClock::NowMicros();
                    const bool healthy = haveStats && net.rtt_us && net.rtt_us < 160000 &&
                        pingUs && pingUs < 160000 && detailNow >= last_pong_received_us_ &&
                        detailNow - last_pong_received_us_ < 2000000 && decodeQueueUs < 60000 &&
                        (net.video_loss_ppm < 10000 || net.video_loss_ppm == UINT32_MAX) &&
                        net.jitter_buffer_us < 120000 && decision.bitrate_kbps >= adaptiveBitrateKbps;
                    detailPass.Observe(detailNow, client_webrtc_stats_us_, healthy, hostPayloadKbps,
                                       decision.bitrate_kbps, adaptiveCapKbps, streamConfig.refresh_hz);
                    lk.unlock();
                    if ((tracePerformance || decision.changed || nowUs >= nextFeedbackLogUs) && haveStats) {
                        nextFeedbackLogUs = nowUs + 5000000ULL;
                        TXDR_LOG_INFO("[rtc-feedback] target_kbps=" + std::to_string(adaptiveBitrateKbps) +
                            " host_kbps=" + std::to_string(hostPayloadKbps) +
                            " rx_kbps=" + std::to_string(net.received_video_kbps) +
                            " loss_ppm=" + std::to_string(net.video_loss_ppm) +
                            " rtt_us=" + std::to_string(net.rtt_us) +
                            " ping_us=" + std::to_string(pingUs) +
                            " jitter_buffer_us=" + std::to_string(net.jitter_buffer_us) +
                            " output_fps=" + std::to_string(static_cast<uint32_t>(diagnostic.host_output_fps + 0.5f)) +
                            " decode_queue_us=" + std::to_string(decodeQueueUs) +
                            " next_kbps=" + std::to_string(decision.bitrate_kbps));
                    }
                    if (decision.bitrate_kbps != adaptiveBitrateKbps &&
                        encoder_.SetBitrateKbps(decision.bitrate_kbps)) {
                        if (decision.bitrate_kbps > adaptiveBitrateKbps && lastFrame.base_nv12) {
                            stillRefresh.Refine(MonotonicClock::NowMicros());
                        } else {
                            stillRefresh = {};
                        }
                        adaptiveBitrateKbps = decision.bitrate_kbps;
                        TXDR_LOG_INFO("WebRTC adaptive bitrate=" + std::to_string(adaptiveBitrateKbps) + " kb/s");
                    } else if (decision.bitrate_kbps != adaptiveBitrateKbps) {
                        TXDR_LOG_WARN("WebRTC adaptive NVENC bitrate update failed: " + encoder_.LastError());
                    }
                    if (decision.send_fps != adaptiveSendFps) {
                        adaptiveSendFps = decision.send_fps;
                        framePeriod = std::chrono::ceil<SteadyClock::duration>(std::chrono::duration<double>(1.0 / adaptiveSendFps));
                        nextCaptureDeadline = SteadyClock::now() + framePeriod;
                        TXDR_LOG_INFO("WebRTC adaptive send cadence=" + std::to_string(adaptiveSendFps) + " fps");
                    }
                    diagnostic.adaptation_state = static_cast<uint8_t>(decision.state);
                    diagnostic.adaptive_send_fps = static_cast<uint8_t>(std::min<uint16_t>(adaptiveSendFps, 255));
                    diagnostic.refresh_hz = adaptiveSendFps;
                    diagnostic.target_bitrate_kbps = adaptiveBitrateKbps;
                    lk.lock();
                }
                telemetry_.bitrate_mbps = static_cast<float>(bytesWindow * 8.0 / (seconds * 1000000.0));
                telemetry_.host_fps = static_cast<float>(framesWindow / seconds);
                telemetry_.tcp_retransmit_ratio_ppm = retransmitRatioPpm;
                if (nowUs > last_pong_received_us_ && nowUs - last_pong_received_us_ > 3000000ULL) {
                    telemetry_.rtt_us = 0;
                }
                diagnostic.rtt_us = telemetry_.rtt_us;
                diagnostic.tcp_retransmit_ratio_ppm = retransmitRatioPpm;
                telemetry_.negotiated_rate_state = diagnostic.negotiated_rate_state;
                telemetry_.negotiated_rate_mbps = diagnostic.link_rate_mbps;
                telemetry_.physical_capability_known = false;
                const auto verdict = ComputeOutputVerdict(
                    diagnostic.stream_width, diagnostic.stream_height,
                    telemetry_.native_width, telemetry_.native_height, diagnostic.refresh_hz,
                    diagnostic.codec, diagnostic.color_space, diagnostic.chroma_mode,
                    diagnostic.host_output_fps, telemetry_.fps, telemetry_.has_client_stats,
                    telemetry_.client_output_width, telemetry_.client_output_height,
                    telemetry_.client_output_flags, telemetry_.has_client_output_metadata,
                    diagnostic.negotiated_rate_state, diagnostic.link_rate_mbps,
                    diagnostic.target_bitrate_kbps);
                diagnostic.verdict_state = static_cast<uint8_t>(verdict.state);
                diagnostic.verdict_reasons = verdict.reasons;
                telemetry_.output_verdict_state = diagnostic.verdict_state;
                telemetry_.output_verdict_reasons = verdict.reasons;
                if (tracePerformance) traceTelemetry = telemetry_;
            }
                if (tracePerformance) {
                    const double divisor = 1000.0 * std::max<uint64_t>(1, framesWindow);
                    TXDR_LOG_INFO("[perf] host_fps=" + std::to_string(framesWindow / seconds) +
                        " ipad_fps=" + std::to_string(traceTelemetry.fps) +
                        " encode_ms=" + std::to_string(encodeUsWindow / divisor) +
                        " send_ms=" + std::to_string(sendUsWindow / divisor) +
                        " decode_ms=" + std::to_string(traceTelemetry.decode_ms) +
                        " render_ms=" + std::to_string(traceTelemetry.render_ms) +
                        (traceTelemetry.has_client_decode_queue_wait
                            ? " queue_ms=" + std::to_string(static_cast<double>(traceTelemetry.client_decode_queue_wait_us) / 1000.0)
                            : "") +
                        " mbps=" + std::to_string(traceTelemetry.bitrate_mbps) +
                        " capture_calls=" + std::to_string(captureCallsWindow) +
                        " capture_fresh=" + std::to_string(captureFreshWindow) +
                        " capture_timeout=" + std::to_string(captureTimeoutWindow) +
                        " source_frame_age_samples=" + std::to_string(sourceFrameAgeSamplesWindow) +
                        " source_frame_age_avg_ms=" + std::to_string(sourceFrameAgeSamplesWindow
                            ? static_cast<double>(sourceFrameAgeUsWindow) / sourceFrameAgeSamplesWindow / 1000.0 : 0.0) +
                        " source_frame_age_max_ms=" + std::to_string(static_cast<double>(sourceFrameAgeUsMax) / 1000.0) +
                        " acquire_avg_ms=" + std::to_string(captureCallsWindow
                            ? static_cast<double>(captureAcquireUsWindow) / captureCallsWindow / 1000.0 : 0.0) +
                        " acquire_max_ms=" + std::to_string(static_cast<double>(captureAcquireUsMax) / 1000.0) +
                        " late_wake_avg_ms=" + std::to_string(captureCallsWindow
                            ? static_cast<double>(lateWakeUsWindow) / captureCallsWindow / 1000.0 : 0.0) +
                        " late_wake_max_ms=" + std::to_string(static_cast<double>(lateWakeUsMax) / 1000.0) +
                        " skipped_slots=" + std::to_string(skippedSlotsWindow) +
                        " monitor_refresh_avg_ms=" + std::to_string(monitorRefreshCallsWindow
                            ? static_cast<double>(monitorRefreshUsWindow) / monitorRefreshCallsWindow / 1000.0 : 0.0) +
                        " monitor_refresh_max_ms=" + std::to_string(static_cast<double>(monitorRefreshUsMax) / 1000.0) +
                        " monitor_pnp_fallbacks=" + std::to_string(monitorFallbacksWindow) +
                        (traceTelemetry.has_client_cadence
                            ? " vsync_hz=" + std::to_string(traceTelemetry.client_cadence.vsync_hz) +
                              " decoded_fps=" + std::to_string(traceTelemetry.client_cadence.decoded_fps) +
                              " submitted_fps=" + std::to_string(traceTelemetry.client_cadence.submitted_fps) +
                              " low_power=" + std::to_string(traceTelemetry.client_cadence.low_power_mode)
                            : "") +
                        " thermal=" + std::to_string(traceTelemetry.client_thermal_state));
                }
            transport_.SendPacket(PacketType::LinkDiagnostics, &diagnostic, sizeof(diagnostic));
            bytesWindow = framesWindow = encodeUsWindow = sendUsWindow = 0;
            captureCallsWindow = captureFreshWindow = captureTimeoutWindow = 0;
            captureAcquireUsWindow = captureAcquireUsMax = 0;
            sourceFrameAgeUsWindow = sourceFrameAgeUsMax = sourceFrameAgeSamplesWindow = 0;
            lateWakeUsWindow = lateWakeUsMax = skippedSlotsWindow = 0;
            monitorRefreshUsWindow = monitorRefreshUsMax = monitorRefreshCallsWindow = monitorFallbacksWindow = 0;
            bwWindowStartUs = nowUs;
        }
        const uint64_t pendingPingUs = ping_sent_us_.load();
        if (nowUs - lastPingUs >= 500000ULL && (!pendingPingUs || nowUs - pendingPingUs >= 2000000ULL)) {
            lastPingUs = nowUs;
            uint64_t pingSentUs = MonotonicClock::NowMicros();
            ping_sent_us_.store(pingSentUs);
            if (!transport_.SendPing(pingSentUs)) ping_sent_us_.compare_exchange_strong(pingSentUs, 0);
        }

        frameWaiter.WaitUntil(nextCaptureDeadline);
        // Skip expired slots without shifting the phase of every future frame.
        const auto wakeTime = SteadyClock::now();
        const auto lateWake = std::max(SteadyClock::duration::zero(), wakeTime - nextCaptureDeadline);
        const uint64_t lateWakeUs = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(lateWake).count());
        lateWakeUsWindow += lateWakeUs;
        lateWakeUsMax = std::max(lateWakeUsMax, lateWakeUs);
        nextCaptureDeadline += framePeriod;
        if (nextCaptureDeadline <= wakeTime) {
            const auto missed = wakeTime - nextCaptureDeadline;
            const uint64_t skipped = static_cast<uint64_t>(missed / framePeriod) + 1;
            skippedSlotsWindow += skipped;
            nextCaptureDeadline += framePeriod * static_cast<SteadyClock::rep>(skipped);
        }

        CapturedGpuFrame gpuFrame{};
        ++captureCallsWindow;
        const uint64_t acquireStartUs = MonotonicClock::NowMicros();
        int capStatus = capture_.AcquireAndConvertFrame(8, gpuFrame); // 8ms cadence for 120Hz
        const uint64_t acquireDurationUs = MonotonicClock::NowMicros() - acquireStartUs;
        captureAcquireUsWindow += acquireDurationUs;
        captureAcquireUsMax = std::max(captureAcquireUsMax, acquireDurationUs);
        if (capStatus > 0) {
            ++captureFreshWindow;
            if (gpuFrame.source_frame_age_valid) {
                sourceFrameAgeUsWindow += gpuFrame.source_frame_age_us;
                sourceFrameAgeUsMax = std::max<uint64_t>(sourceFrameAgeUsMax, gpuFrame.source_frame_age_us);
                ++sourceFrameAgeSamplesWindow;
            }
        } else if (capStatus == 0) {
            ++captureTimeoutWindow;
        }
        if (capStatus < 0) {
            TXDR_LOG_WARN("DXGI Desktop Duplication lost (resolution/UAC/desktop switch) -> reinitializing capture.");
            nextDesktopCheckUs = 0;
            reconfig_requested_.store(true);
            continue;
        }
        if (transport_.ConsumeWebRtcKeyframeRequest() ||
            (streamConfig.codec == VideoCodec::H264 && refresh.Due(MonotonicClock::NowMicros())))
            idr_requested_.store(true);
        const auto detailKbps = adaptiveBitrateKbps && !idr_requested_.load()
            ? detailPass.Due(MonotonicClock::NowMicros(), adaptiveBitrateKbps) : 0u;
        if (capStatus == 0) {
            if (!lastFrame.base_p010 && !lastFrame.base_nv12) continue;
            if (!detailKbps && !idr_requested_.load() && !(adaptiveBitrateKbps &&
                transport_.IsWebRtc() && stillRefresh.Due(MonotonicClock::NowMicros()))) continue;
        } else if (adaptiveBitrateKbps && transport_.IsWebRtc()) {
            stillRefresh.Fresh(MonotonicClock::NowMicros());
        }

        const bool forceIdr = idr_requested_.exchange(false);
        if (capStatus > 0) {
            lastFrame = gpuFrame;
        } else {
            // A decoder can request fresh parameter sets while the desktop is static.
            // DXGI confirmed no change, so its last converted textures are still current.
            gpuFrame = lastFrame;
            gpuFrame.capture_qpc_us = MonotonicClock::NowMicros();
            gpuFrame.capture_us = 0;
            gpuFrame.convert_us = 0;
        }
        auto* baseTexture = gpuFrame.base_nv12 ? gpuFrame.base_nv12 : gpuFrame.base_p010;
        if (forceIdr) detailPass.Reset();
        const bool refine = !forceIdr && detailKbps && encoder_.SetBitrateKbps(detailKbps);
        if (!encoder_.EncodeFrame(baseTexture, gpuFrame.chroma_p010, forceIdr, enc)) {
            TXDR_LOG_ERR("NVENC frame failed: " + encoder_.LastError());
            transport_.Disconnect();
            HandleClientDisconnected();
            continue;
        }

        if (refine) {
            detailPass.Sent(MonotonicClock::NowMicros(), static_cast<uint32_t>(enc.base_bitstream.size()), adaptiveBitrateKbps);
            if (!encoder_.SetBitrateKbps(adaptiveBitrateKbps)) {
                TXDR_LOG_WARN("WebRTC detail budget restore failed; rebuilding the encoder.");
                reconfig_requested_.store(true);
                continue;
            }
        }
        const auto& cfg = streamConfig;
        uint32_t fid = frame_id_counter_++;
        if (tracePerformance && cfg.codec == VideoCodec::H264 && enc.is_keyframe) {
            TXDR_LOG_INFO("[perf] WebRTC keyframe id=" + std::to_string(fid) +
                          " bytes=" + std::to_string(enc.base_bitstream.size()) +
                          " requested=" + (forceIdr ? "true" : "false"));
        }
        bool dual444 = (gpuFrame.chroma_p010 != nullptr && !enc.chroma_bitstream.empty());

        uint32_t instKbps = 0;
        {
            std::lock_guard<std::mutex> lk(tel_mu_);
            instKbps = static_cast<uint32_t>(telemetry_.bitrate_mbps * 1000.0f);
        }

        VideoFrameMeta baseMeta{};
        baseMeta.frame_id = fid;
        baseMeta.width = gpuFrame.width;
        baseMeta.height = gpuFrame.height;
        baseMeta.codec = static_cast<uint8_t>(cfg.codec);
        baseMeta.chroma_mode = static_cast<uint8_t>(dual444 ? ChromaMode::DualHw444BaseY : ChromaMode::Yuv420);
        baseMeta.color_space = static_cast<uint8_t>(cfg.color_space);
        baseMeta.flags = (enc.is_keyframe ? kVideoFlagKeyframe | kVideoFlagHasConfig : 0) |
                         (dual444 ? 0 : kVideoFlagPairEnd);
        baseMeta.capture_us = gpuFrame.capture_us;
        baseMeta.convert_us = gpuFrame.convert_us;
        baseMeta.encode_us = enc.encode_us;
        baseMeta.capture_qpc_us = gpuFrame.capture_qpc_us;
        baseMeta.bitrate_kbps = instKbps;

        const uint64_t sendStartUs = MonotonicClock::NowMicros();
        if (!transport_.SendVideoFrame(baseMeta, enc.base_bitstream.data(), static_cast<uint32_t>(enc.base_bitstream.size()))) {
            transport_.Disconnect();
            continue;
        }
        if (enc.is_keyframe && transport_.IsWebRtc()) {
            refresh.Sent(MonotonicClock::NowMicros());
            TXDR_LOG_INFO("WebRTC IDR submitted, bytes=" + std::to_string(enc.base_bitstream.size()) +
                          " target_kbps=" + std::to_string(adaptiveBitrateKbps));
        }
        bytesWindow += enc.base_bitstream.size();

        if (dual444) {
            VideoFrameMeta chromaMeta = baseMeta;
            chromaMeta.height = static_cast<uint16_t>(gpuFrame.height * 2);
            chromaMeta.chroma_mode = static_cast<uint8_t>(ChromaMode::DualHw444ChromaUV);
            chromaMeta.flags = (enc.is_keyframe ? kVideoFlagKeyframe | kVideoFlagHasConfig : 0) | kVideoFlagPairEnd;
            if (!transport_.SendVideoFrame(chromaMeta, enc.chroma_bitstream.data(), static_cast<uint32_t>(enc.chroma_bitstream.size()))) {
                transport_.Disconnect();
                continue;
            }
            bytesWindow += enc.chroma_bitstream.size();
        }
        if (!firstFrameSent) {
            TXDR_LOG_INFO("First video frame sent: id=" + std::to_string(fid) +
                          (dual444 ? ", base + chroma" : ", base only"));
            firstFrameSent = true;
        }
        ++framesWindow;
        encodeUsWindow += enc.encode_us;
        sendUsWindow += MonotonicClock::NowMicros() - sendStartUs;
        {
            std::lock_guard<std::mutex> lk(tel_mu_);
            telemetry_.capture_ms = static_cast<float>(gpuFrame.capture_us) / 1000.0f;
            telemetry_.convert_ms = static_cast<float>(gpuFrame.convert_us) / 1000.0f;
            telemetry_.encode_ms  = static_cast<float>(enc.encode_us) / 1000.0f;
        }
    }
}

} // namespace tetherxdr

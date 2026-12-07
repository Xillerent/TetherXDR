#pragma once

#include "core/config.h"
#include "vdd/vdd_manager.h"
#include "capture/dxgi_capture.h"
#include "encode/nvenc_encoder.h"
#include "transport/wired_transport.h"
#include "input/input_injector.h"
#include "input/virtual_keyboard.h"
#include "audio/wasapi_capture.h"

#include <atomic>
#include <mutex>
#include <optional>
#include <thread>
#include <string>

namespace tetherxdr {

class TetherEngine {
public:
    TetherEngine();
    ~TetherEngine();

    bool Start();
    void Stop();

    AppConfig GetConfig();
    void UpdateConfig(const AppConfig& newCfg);
    void ForceReconnect();
    void NotifyPowerEvent(bool isSuspendingOrLocked);
    void NotifyDisplayTopologyChanged() { display_topology_changed_.store(true); }

    LiveTelemetry GetTelemetry();

private:
    void MainLoop();
    void HandleIncomingPacket(const PacketHeader& hdr, const std::vector<uint8_t>& payload);
    void HandleClientDisconnected();
    void ReleaseVirtualKeyboard();
    void PumpVirtualKeyboard(uint64_t nowUs);
    void StartHostCursorSender();
    void StopHostCursorSender();
    void HostCursorSenderLoop();
    enum class SetupResult : uint32_t { Ready, Display, Capture, Encoder };
    SetupResult StartStreamingPipeline(const AppConfig& cfg, uint32_t bitrateKbps, bool reuseDisplay);
    void StopStreamingPipeline();
    void ApplyPreferredDisplayPlacement(VirtualDisplayPlacement placement);
    void RememberDisplayRect(const RECT& rect);
    DisplayTargetStatusPayload SnapshotDisplayStatus(uint32_t requestId = 0, uint8_t status = 0);

    std::mutex cfg_mu_;
    AppConfig config_;
    WirelessProfilePayload wireless_profile_;
    WebRtcQualityPayload web_rtc_quality_{};
    uint16_t session_native_width_ = 0;
    uint16_t session_native_height_ = 0;

    // Mirror mode captures a physical output as a stream choice only. The VDD
    // remains attached at its configured Windows mode for a clean return path.
    std::mutex mirror_mu_;
    bool physical_mirror_active_ = false;
    bool display_selection_explicit_ = false;
    std::string physical_mirror_id_;
    uint16_t mirror_output_width_ = 0;
    uint16_t mirror_output_height_ = 0;
    uint16_t mirror_scale_ = 0;
    uint32_t mirror_request_id_ = 0;
    bool mirror_switch_pending_ = false;
    uint64_t mirror_request_version_ = 0;
    uint64_t pipeline_selection_version_ = 0;
    bool applied_physical_mirror_active_ = false;
    std::string applied_physical_mirror_id_;
    uint16_t applied_output_width_ = 0;
    uint16_t applied_output_height_ = 0;
    uint16_t applied_scale_ = 100;
    MonitorTargetInfo applied_capture_monitor_{};
    MonitorTargetInfo capture_monitor_{};

    std::mutex tel_mu_;
    LiveTelemetry telemetry_;
    std::atomic<uint64_t> ping_sent_us_{0};
    uint64_t last_pong_received_us_ = 0; // Protected by tel_mu_.

    VddManager vdd_;
    DxgiCapture capture_;
    DualNvEncEngine encoder_;
    WiredTransport transport_;
    InputInjector input_;
    VirtualKeyboard keyboard_;
    // Serializes stream eligibility with keyboard state updates and lifecycle cleanup.
    std::mutex keyboard_mu_;
    uint64_t last_keyboard_packet_us_ = 0;
    WasapiLoopbackCapture audio_;

    std::atomic<bool> running_{false};
    std::atomic<bool> hello_received_{false};
    std::atomic<bool> client_backgrounded_{false};
    std::atomic<bool> host_disconnect_requested_{false};
    std::atomic<bool> reconnect_requested_{false};
    std::atomic<bool> reconfig_requested_{false};
    std::atomic<bool> idr_requested_{false};
    std::atomic<bool> suspended_or_locked_{false};
    std::atomic<bool> streaming_active_{false};
    std::atomic<bool> input_target_ready_{false};
    std::atomic<bool> display_topology_changed_{false};
    std::atomic<bool> host_cursor_client_supported_{false};
    std::atomic<bool> host_cursor_native_supported_{false};
    std::atomic<bool> host_cursor_sender_running_{false};
    std::thread host_cursor_sender_thread_;
    std::mutex host_cursor_target_mu_;
    RECT host_cursor_target_rect_{};
    uint32_t host_cursor_sequence_ = 0;
    std::atomic<uint32_t> host_cursor_image_id_{0};

    std::thread worker_thread_;
    MonitorTargetInfo active_monitor_{};
    std::optional<RECT> remembered_display_rect_;
    VirtualDisplayPlacement last_applied_display_placement_ = VirtualDisplayPlacement::WindowsManaged;
    uint32_t frame_id_counter_{1};
    // Optional input trace, updated only by the receiver thread.
    float trace_pen_min_ = 0;
    float trace_pen_max_ = 0;
    uint32_t trace_pen_moves_ = 0;
    uint64_t last_webrtc_pen_move_us_ = 0;
};

} // namespace tetherxdr

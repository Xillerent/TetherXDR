#pragma once

#include "core/config.h"
#include "vdd/vdd_manager.h"
#include "capture/dxgi_capture.h"
#include "encode/nvenc_encoder.h"
#include "transport/wired_transport.h"
#include "input/input_injector.h"
#include "audio/wasapi_capture.h"

#include <atomic>
#include <mutex>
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

    LiveTelemetry GetTelemetry();

private:
    void MainLoop();
    void HandleIncomingPacket(const PacketHeader& hdr, const std::vector<uint8_t>& payload);
    void HandleClientDisconnected();
    enum class SetupResult : uint32_t { Ready, Display, Capture, Encoder };
    SetupResult StartStreamingPipeline(const AppConfig& cfg, bool reuseDisplay);
    void StopStreamingPipeline();

    std::mutex cfg_mu_;
    AppConfig config_;

    std::mutex tel_mu_;
    LiveTelemetry telemetry_;

    VddManager vdd_;
    DxgiCapture capture_;
    DualNvEncEngine encoder_;
    WiredTransport transport_;
    InputInjector input_;
    WasapiLoopbackCapture audio_;

    std::atomic<bool> running_{false};
    std::atomic<bool> hello_received_{false};
    std::atomic<bool> client_backgrounded_{false};
    std::atomic<bool> reconnect_requested_{false};
    std::atomic<bool> reconfig_requested_{false};
    std::atomic<bool> idr_requested_{false};
    std::atomic<bool> suspended_or_locked_{false};
    std::atomic<bool> streaming_active_{false};
    std::atomic<bool> input_target_ready_{false};

    std::thread worker_thread_;
    MonitorTargetInfo active_monitor_{};
    uint32_t frame_id_counter_{1};
    // Optional input trace, updated only by the receiver thread.
    float trace_pen_min_ = 0;
    float trace_pen_max_ = 0;
    uint32_t trace_pen_moves_ = 0;
};

} // namespace tetherxdr

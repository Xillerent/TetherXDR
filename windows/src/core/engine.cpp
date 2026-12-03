#include "core/engine.h"
#include "output_verdict.h"
#include "core/usb_link_diagnostic.h"
#include "core/clock.h"
#include "core/logger.h"
#include "transport/usbmux_client.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <thread>

namespace {
using SteadyClock = std::chrono::steady_clock;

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
    StopStreamingPipeline();
    input_.Shutdown();
    vdd_.DeactivateVirtualDisplay();
}

AppConfig TetherEngine::GetConfig() {
    std::lock_guard<std::mutex> lk(cfg_mu_);
    return config_;
}

void TetherEngine::UpdateConfig(const AppConfig& newCfg) {
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        const auto& prev = config_;
        if ((prev.pen_input_enabled && !newCfg.pen_input_enabled) ||
            (prev.touch_input_enabled && !newCfg.touch_input_enabled)) {
            input_.ResetActivePointers();
        }
        if (prev.transport_mode != newCfg.transport_mode || prev.tcp_port != newCfg.tcp_port ||
            prev.wired_nic_ip != newCfg.wired_nic_ip) {
            reconnect_requested_.store(true);
        }
        if (prev.width != newCfg.width || prev.height != newCfg.height || prev.refresh_hz != newCfg.refresh_hz ||
            prev.codec != newCfg.codec || prev.chroma_mode != newCfg.chroma_mode || prev.color_space != newCfg.color_space ||
            prev.bitrate_mbps != newCfg.bitrate_mbps || prev.audio_enabled != newCfg.audio_enabled ||
            prev.mirror_mode != newCfg.mirror_mode || prev.auto_vdd_manage != newCfg.auto_vdd_manage) {
            reconfig_requested_.store(true);
        }
        config_ = newCfg;
    }
    TXDR_LOG_INFO("Configuration updated: " + std::to_string(newCfg.width) + "x" +
                  std::to_string(newCfg.height) + "@" + std::to_string(newCfg.refresh_hz) +
                  "Hz bitrate=" + std::to_string(newCfg.bitrate_mbps) + "Mbps");
}

void TetherEngine::ForceReconnect() {
    reconnect_requested_.store(true);
}

void TetherEngine::NotifyPowerEvent(bool isSuspendingOrLocked) {
    suspended_or_locked_.store(isSuspendingOrLocked);
    if (isSuspendingOrLocked) input_.ResetActivePointers();
    if (transport_.IsConnected()) {
        DisplayStatePayload st{};
        st.state = static_cast<uint8_t>(isSuspendingOrLocked ? DisplayPowerState::PcLockedOrSleep : DisplayPowerState::Active);
        transport_.SendPacket(PacketType::DisplayState, &st, sizeof(st));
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
    const bool isInput = type == PacketType::InputPen || type == PacketType::InputTouch ||
                         type == PacketType::InputReset;
    if (isInput) {
        if (!input_target_ready_.load() || !transport_.IsConnected() || suspended_or_locked_.load()) return;
    } else if (type != PacketType::HelloReq && !streaming_active_.load()) {
        return;
    }
    static const bool traceInput = GetEnvironmentVariableW(L"TETHERXDR_INPUT_TRACE", nullptr, 0) != 0;
    switch (type) {
    case PacketType::HelloReq: {
        if (payload.size() >= sizeof(HelloReqPayload)) {
            HelloReqPayload req{};
            std::memcpy(&req, payload.data(), sizeof(req));
            req.device_name[63] = '\0';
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

    case PacketType::ClientBackground:
        if (payload.empty()) client_backgrounded_.store(true);
        break;

    case PacketType::KeyframeReq:
        idr_requested_.store(true);
        break;

    case PacketType::InputReset:
        if (payload.empty()) {
            input_.RecreateDevices();
            TXDR_LOG_INFO("Reset Windows pen and touch devices at iPad request.");
        }
        break;

    case PacketType::InputPen: {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        if (config_.pen_input_enabled && payload.size() >= sizeof(PenEventPayload)) {
            PenEventPayload ev{};
            std::memcpy(&ev, payload.data(), sizeof(ev));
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
            }
            telemetry_.has_client_decode_queue_wait = payload.size() >= sizeof(st) + sizeof(ClientCadenceStats) + sizeof(ClientDecodeQueueStats);
            telemetry_.client_decode_queue_wait_us = 0;
            if (telemetry_.has_client_decode_queue_wait) {
                ClientDecodeQueueStats queueStats{};
                std::memcpy(&queueStats, payload.data() + sizeof(st) + sizeof(ClientCadenceStats), sizeof(queueStats));
                telemetry_.client_decode_queue_wait_us = queueStats.mean_wait_us;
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
        break;

    default:
        break;
    }
}

void TetherEngine::HandleClientDisconnected() {
    TXDR_LOG_INFO("iPad stream disconnected.");
    input_target_ready_.store(false);
    input_.ResetActivePointers();
    std::lock_guard<std::mutex> lk(tel_mu_);
    telemetry_.connected = false;
    telemetry_.status_text = "Waiting for iPad";
    telemetry_.active_transport = "None";
    telemetry_.has_client_stats = false;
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
}

TetherEngine::SetupResult TetherEngine::StartStreamingPipeline(const AppConfig& cfg, bool reuseDisplay) {
    StopStreamingPipeline();

    active_monitor_ = reuseDisplay ? vdd_.FindVirtualMonitor() : MonitorTargetInfo{};
    if (active_monitor_.found && !cfg.mirror_mode &&
        (active_monitor_.width != cfg.width || active_monitor_.height != cfg.height ||
         active_monitor_.refresh_hz != cfg.refresh_hz)) {
        active_monitor_ = {};
    }
    if (!active_monitor_.found && cfg.auto_vdd_manage) {
        if (!vdd_.ActivateVirtualDisplay(cfg, active_monitor_)) {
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

    input_.SetTargetMonitorRect(active_monitor_.desktop_rect);
    // Keep an established input target usable while only video capture or encoding recovers.
    input_target_ready_.store(transport_.IsConnected());

    bool dual444 = (cfg.chroma_mode == ChromaMode::DualHw444BaseY);
    if (!capture_.Initialize(active_monitor_.device_name, cfg.width, cfg.height, dual444, cfg.color_space)) {
        TXDR_LOG_ERR("DxgiCapture::Initialize failed.");
        return SetupResult::Capture;
    }

    if (!encoder_.Initialize(capture_.GetDevice(), cfg.width, cfg.height, cfg.refresh_hz, cfg.bitrate_mbps, dual444)) {
        TXDR_LOG_ERR("NVENC initialization failed: " + encoder_.LastError());
        capture_.Shutdown();
        return SetupResult::Encoder;
    }

    if (cfg.audio_enabled) {
        audio_.Start([this](const AudioPacketMeta& meta, const uint8_t* pcm, uint32_t bytes) {
            if (transport_.IsConnected()) {
                transport_.SendAudioPacket(meta, pcm, bytes);
            }
        });
    }

    {
        std::lock_guard<std::mutex> lk(tel_mu_);
        telemetry_.vdd_active = true;
        telemetry_.vdd_installed = vdd_.IsDriverInstalled();
        telemetry_.active_width = cfg.width;
        telemetry_.active_height = cfg.height;
        telemetry_.active_hz = cfg.refresh_hz;
        telemetry_.active_codec = static_cast<uint8_t>(cfg.codec);
        telemetry_.active_color_space = static_cast<uint8_t>(cfg.color_space);
        telemetry_.active_chroma_mode = static_cast<uint8_t>(cfg.chroma_mode);
    }

    streaming_active_.store(true);
    idr_requested_.store(true);
    TXDR_LOG_INFO("Streaming pipeline live (" + std::to_string(cfg.width) + "x" +
                  std::to_string(cfg.height) + "@" + std::to_string(cfg.refresh_hz) +
                  "Hz, Dual444=" + (dual444 ? "ON" : "OFF") + ")");
    return SetupResult::Ready;
}

void TetherEngine::StopStreamingPipeline() {
    streaming_active_.store(false);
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
    uint64_t lastUsbDiagQueryUs = 0;
    UsbLinkEvidence usbLinkEvidence{};
    bool usbDiagQueried = false;
    uint64_t bytesWindow = 0;
    uint64_t bwWindowStartUs = MonotonicClock::NowMicros();
    const bool tracePerformance = GetEnvironmentVariableW(L"TETHERXDR_PERF_TRACE", nullptr, 0) != 0;
    uint64_t framesWindow = 0, encodeUsWindow = 0, sendUsWindow = 0;
    DualEncodedResult enc{}; // Reuse bitstream storage across frames.
    CapturedGpuFrame lastFrame{}; // Textures belong to the current capture pipeline.
    AppConfig streamConfig;
    bool firstFrameSent = false;
    FrameDeadlineWaiter frameWaiter;
    SteadyClock::time_point nextCaptureDeadline{};
    SteadyClock::duration framePeriod{};
    int32_t connectedUsbId = 0;
    int32_t retainedUsbId = 0;
    bool displayHeld = false;
    uint64_t displayReleaseUs = 0;
    const auto releaseDisplay = [&] {
        vdd_.DeactivateVirtualDisplay();
        displayHeld = false;
        retainedUsbId = 0;
        displayReleaseUs = 0;
        std::lock_guard<std::mutex> lk(tel_mu_);
        telemetry_.vdd_active = false;
    };

    while (running_.load()) {
        const bool forcedReconnect = reconnect_requested_.exchange(false);
        if (forcedReconnect || !transport_.IsConnected() || client_backgrounded_.load()) {
            transport_.Disconnect(); // Join the receiver before consuming its last lifecycle packet.
            const bool backgrounded = client_backgrounded_.exchange(false);
            const uint64_t nowUs = MonotonicClock::NowMicros();
            if (streaming_active_.load() || nextSetupAttemptUs != 0) {
                const bool wasStreaming = streaming_active_.load();
                nextSetupAttemptUs = 0;
                lastFrame = {};
                StopStreamingPipeline();
                HandleClientDisconnected();
                if (!forcedReconnect && wasStreaming && (backgrounded || connectedUsbId != 0)) {
                    displayHeld = true;
                    retainedUsbId = connectedUsbId;
                    // A deliberate iPad pause holds its display while this USB device stays attached.
                    // An unexpected USB drop or direct-TCP pause gets a bounded recovery window.
                    displayReleaseUs = backgrounded && retainedUsbId != 0 ? 0
                        : nowUs + (backgrounded ? 60000000ULL : 8000000ULL);
                    TXDR_LOG_INFO(backgrounded ? "iPad backgrounded; holding display topology."
                                               : "USB stream interrupted; holding display for reconnect.");
                } else if (!displayHeld || forcedReconnect) {
                    releaseDisplay();
                }
            }
            if (displayHeld && (forcedReconnect || (displayReleaseUs != 0 && nowUs >= displayReleaseUs))) {
                releaseDisplay();
            }
            if (nowUs - lastProbeUs >= 500000ULL) { // Probe every 500ms
                lastProbeUs = nowUs;
                bool muxOk = UsbMuxClient::IsServiceAvailable();
                bool vddOk = vdd_.IsDriverInstalled();
                {
                    std::lock_guard<std::mutex> lk(tel_mu_);
                    telemetry_.usbmux_available = muxOk;
                    telemetry_.vdd_installed = vddOk;
                }

                AppConfig cfg = GetConfig();
                std::string activeTx;
                hello_received_.store(false);
                input_target_ready_.store(false);
                bool usbDevicePresent = false;
                if (transport_.Connect(cfg, activeTx, &usbDevicePresent, &connectedUsbId, retainedUsbId)) {
                    nextSetupAttemptUs = 0;
                    handshakeDeadlineUs = MonotonicClock::NowMicros() + 3000000ULL;
                    std::lock_guard<std::mutex> lk(tel_mu_);
                    telemetry_.active_transport = activeTx;
                    telemetry_.status_text = "Waiting for iPad handshake";
                } else {
                    if (displayHeld && retainedUsbId != 0 && !usbDevicePresent) releaseDisplay();
                    std::lock_guard<std::mutex> lk(tel_mu_);
                    telemetry_.vdd_active = displayHeld;
                    telemetry_.status_text = displayHeld ? "Paused: waiting for iPad to return"
                        : usbDevicePresent ? "USB device present" : "Waiting for iPad";
                }
            }
            Sleep(50);
            continue;
        }

        if (!hello_received_.load()) {
            if (MonotonicClock::NowMicros() >= handshakeDeadlineUs) {
                TXDR_LOG_WARN("No protocol handshake from wired peer.");
                transport_.Disconnect();
                HandleClientDisconnected();
            } else {
                Sleep(10);
            }
            continue;
        }

        const bool settingsChanged = reconfig_requested_.exchange(false);
        if (!settingsChanged && !streaming_active_.load() && MonotonicClock::NowMicros() < nextSetupAttemptUs) {
            Sleep(50);
            continue;
        }
        if (settingsChanged || !streaming_active_.load()) {
            lastFrame = {};
            firstFrameSent = false;
            bytesWindow = framesWindow = encodeUsWindow = sendUsWindow = 0;
            bwWindowStartUs = MonotonicClock::NowMicros();
            streamConfig = GetConfig();
            const auto& cfg = streamConfig;
            const uint16_t targetFps = std::max<uint16_t>(1, cfg.refresh_hz);
            framePeriod = std::chrono::ceil<SteadyClock::duration>(
                std::chrono::duration<double>(1.0 / targetFps));
            nextCaptureDeadline = SteadyClock::now();
            const auto setup = StartStreamingPipeline(cfg, displayHeld && !settingsChanged);
            if (setup != SetupResult::Ready) {
                // The iPad is already reachable. Keep its session while the display driver recovers.
                StopStreamingPipeline();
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
                nextSetupAttemptUs = MonotonicClock::NowMicros() + 3000000ULL;
                continue;
            }
            if (displayHeld) {
                TXDR_LOG_INFO("iPad stream recovered after holding display topology.");
                displayHeld = false;
                retainedUsbId = 0;
                displayReleaseUs = 0;
            }
            HelloAckPayload ack{};
            ack.stream_width = cfg.width;
            ack.stream_height = cfg.height;
            ack.refresh_hz = cfg.refresh_hz;
            ack.codec = static_cast<uint8_t>(cfg.codec);
            ack.chroma_mode = static_cast<uint8_t>(cfg.chroma_mode);
            ack.color_space = static_cast<uint8_t>(cfg.color_space);
            ack.audio_enabled = cfg.audio_enabled ? 1 : 0;
            ack.target_bitrate_kbps = cfg.bitrate_mbps * 1000u;
            ack.host_time_us = MonotonicClock::NowMicros();
            {
                std::lock_guard<std::mutex> lk(tel_mu_);
                ack.transport_active = telemetry_.active_transport == "Wired NIC" ? 2 : 1;
                telemetry_.vdd_problem = 0;
                telemetry_.connected = true;
                telemetry_.status_text = "Connected (" + telemetry_.active_transport + ")";
            }
            if (!transport_.SendPacket(PacketType::HelloAck, &ack, sizeof(ack))) {
                transport_.Disconnect();
                HandleClientDisconnected();
                continue;
            }
        }

        uint64_t nowUs = MonotonicClock::NowMicros();
        if (nowUs - bwWindowStartUs >= 1000000ULL) {
            const double seconds = (nowUs - bwWindowStartUs) / 1000000.0;
            std::string activeTransport;
            {
                std::lock_guard<std::mutex> lk(tel_mu_);
                activeTransport = telemetry_.active_transport;
            }
            LinkDiagnosticsPayload diagnostic{};
            diagnostic.transport_active = activeTransport == "Wired NIC" ? 2 : 1;
            if (diagnostic.transport_active == 1 &&
                (!usbDiagQueried || (nowUs - lastUsbDiagQueryUs) >= 5000000ULL)) {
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
            } else {
                diagnostic.negotiated_rate_state = usbLinkEvidence.rateState;
                diagnostic.link_rate_mbps = usbLinkEvidence.rateMbps;
            }
            diagnostic.physical_capability_known = 0; // The cable itself is not identified or tested.
            diagnostic.codec = static_cast<uint8_t>(streamConfig.codec);
            diagnostic.stream_width = streamConfig.width;
            diagnostic.stream_height = streamConfig.height;
            diagnostic.refresh_hz = streamConfig.refresh_hz;
            diagnostic.color_space = static_cast<uint8_t>(streamConfig.color_space);
            diagnostic.chroma_mode = static_cast<uint8_t>(streamConfig.chroma_mode);
            diagnostic.target_bitrate_kbps = streamConfig.bitrate_mbps * 1000u;
            diagnostic.measured_payload_kbps = static_cast<uint32_t>(bytesWindow * 8.0 / (seconds * 1000.0));
            diagnostic.host_output_fps = static_cast<float>(framesWindow / seconds);
            {
                std::lock_guard<std::mutex> lk(tel_mu_);
                telemetry_.bitrate_mbps = static_cast<float>(bytesWindow * 8.0 / (seconds * 1000000.0));
                telemetry_.host_fps = static_cast<float>(framesWindow / seconds);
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
                if (tracePerformance) {
                    const double divisor = 1000.0 * std::max<uint64_t>(1, framesWindow);
                    TXDR_LOG_INFO("[perf] host_fps=" + std::to_string(framesWindow / seconds) +
                        " ipad_fps=" + std::to_string(telemetry_.fps) +
                        " encode_ms=" + std::to_string(encodeUsWindow / divisor) +
                        " send_ms=" + std::to_string(sendUsWindow / divisor) +
                        " decode_ms=" + std::to_string(telemetry_.decode_ms) +
                        " render_ms=" + std::to_string(telemetry_.render_ms) +
                        (telemetry_.has_client_decode_queue_wait
                            ? " queue_ms=" + std::to_string(static_cast<double>(telemetry_.client_decode_queue_wait_us) / 1000.0)
                            : "") +
                        " mbps=" + std::to_string(telemetry_.bitrate_mbps) +
                        (telemetry_.has_client_cadence
                            ? " vsync_hz=" + std::to_string(telemetry_.client_cadence.vsync_hz) +
                              " decoded_fps=" + std::to_string(telemetry_.client_cadence.decoded_fps) +
                              " submitted_fps=" + std::to_string(telemetry_.client_cadence.submitted_fps) +
                              " low_power=" + std::to_string(telemetry_.client_cadence.low_power_mode)
                            : "") +
                        " thermal=" + std::to_string(telemetry_.client_thermal_state));
                }
            }
            transport_.SendPacket(PacketType::LinkDiagnostics, &diagnostic, sizeof(diagnostic));
            bytesWindow = framesWindow = encodeUsWindow = sendUsWindow = 0;
            bwWindowStartUs = nowUs;
        }
        if (nowUs - lastPingUs >= 500000ULL) {
            lastPingUs = nowUs;
            transport_.SendPing();
        }

        if (suspended_or_locked_.load()) {
            Sleep(100);
            continue;
        }

        frameWaiter.WaitUntil(nextCaptureDeadline);
        // Keep the target cadence through ordinary timer overshoot. After a full
        // missed period, rebase so we never replay a backlog of capture slots.
        nextCaptureDeadline += framePeriod;
        const auto wakeTime = SteadyClock::now();
        if (nextCaptureDeadline <= wakeTime) nextCaptureDeadline = wakeTime + framePeriod;

        CapturedGpuFrame gpuFrame{};
        int capStatus = capture_.AcquireAndConvertFrame(8, gpuFrame); // 8ms cadence for 120Hz
        if (capStatus < 0) {
            TXDR_LOG_WARN("DXGI Desktop Duplication lost (resolution/UAC/desktop switch) -> reinitializing capture.");
            Sleep(150);
            reconfig_requested_.store(true);
            continue;
        }
        if (capStatus == 0 && (!lastFrame.base_p010 || !idr_requested_.load())) continue;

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
        if (!encoder_.EncodeFrame(gpuFrame.base_p010, gpuFrame.chroma_p010, forceIdr, enc)) {
            TXDR_LOG_ERR("NVENC frame failed: " + encoder_.LastError());
            transport_.Disconnect();
            HandleClientDisconnected();
            continue;
        }

        const auto& cfg = streamConfig;
        uint32_t fid = frame_id_counter_++;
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

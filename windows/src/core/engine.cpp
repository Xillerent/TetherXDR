#include "core/engine.h"
#include "core/clock.h"
#include "core/logger.h"
#include "transport/usbmux_client.h"

#include <algorithm>
#include <chrono>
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
    input_.Initialize();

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
    vdd_.DeactivateVirtualDisplay();
    input_.Shutdown();
}

AppConfig TetherEngine::GetConfig() {
    std::lock_guard<std::mutex> lk(cfg_mu_);
    return config_;
}

void TetherEngine::UpdateConfig(const AppConfig& newCfg) {
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        config_ = newCfg;
    }
    reconfig_requested_.store(true);
    TXDR_LOG_INFO("Configuration updated: " + std::to_string(newCfg.width) + "x" +
                  std::to_string(newCfg.height) + "@" + std::to_string(newCfg.refresh_hz) +
                  "Hz bitrate=" + std::to_string(newCfg.bitrate_mbps) + "Mbps");
}

void TetherEngine::ForceReconnect() {
    reconnect_requested_.store(true);
}

void TetherEngine::NotifyPowerEvent(bool isSuspendingOrLocked) {
    suspended_or_locked_.store(isSuspendingOrLocked);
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
    if (type != PacketType::HelloReq && !streaming_active_.load()) return;
    if (suspended_or_locked_.load() && (type == PacketType::InputPen || type == PacketType::InputTouch)) return;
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
            }
            hello_received_.store(true);
        }
        break;
    }

    case PacketType::KeyframeReq:
        idr_requested_.store(true);
        break;

    case PacketType::InputPen: {
        AppConfig cfg = GetConfig();
        if (cfg.pen_input_enabled && payload.size() >= sizeof(PenEventPayload)) {
            PenEventPayload ev{};
            std::memcpy(&ev, payload.data(), sizeof(ev));
            input_.InjectPenEvent(ev);
        }
        break;
    }

    case PacketType::InputTouch: {
        AppConfig cfg = GetConfig();
        if (cfg.touch_input_enabled && payload.size() >= sizeof(TouchBatchHeader)) {
            TouchBatchHeader th{};
            std::memcpy(&th, payload.data(), sizeof(th));
            size_t count = th.count;
            if (payload.size() >= sizeof(TouchBatchHeader) + count * sizeof(TouchPoint)) {
                std::vector<TouchPoint> pts(count);
                if (count > 0) {
                    std::memcpy(pts.data(), payload.data() + sizeof(TouchBatchHeader), count * sizeof(TouchPoint));
                    input_.InjectTouchBatch(pts);
                }
            }
        }
        break;
    }

    case PacketType::ClientStats: {
        if (payload.size() >= sizeof(ClientStatsPayload)) {
            ClientStatsPayload st{};
            std::memcpy(&st, payload.data(), sizeof(st));
            std::lock_guard<std::mutex> lk(tel_mu_);
            telemetry_.has_client_stats = true;
            telemetry_.fps = st.fps;
            telemetry_.decode_ms = static_cast<float>(st.decode_us) / 1000.0f;
            telemetry_.render_ms = static_cast<float>(st.render_us) / 1000.0f;
            telemetry_.transfer_ms = static_cast<float>(st.transfer_us) / 1000.0f;
            telemetry_.client_hw_decode = (st.decoder_is_hw != 0);
            telemetry_.dropped_frames = st.dropped_frames;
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
    TXDR_LOG_WARN("iPad disconnected -> tearing down stream and restoring display topology.");
    std::lock_guard<std::mutex> lk(tel_mu_);
    telemetry_.connected = false;
    telemetry_.status_text = "Waiting for iPad";
    telemetry_.active_transport = "None";
    telemetry_.has_client_stats = false;
    telemetry_.device_name.clear();
    telemetry_.fps = 0.0f;
    telemetry_.bitrate_mbps = 0.0f;
}

bool TetherEngine::StartStreamingPipeline(const AppConfig& cfg) {
    StopStreamingPipeline();

    if (cfg.auto_vdd_manage) {
        if (!vdd_.ActivateVirtualDisplay(cfg, active_monitor_)) {
            TXDR_LOG_ERR("Failed to locate/activate display target.");
            return false;
        }
    } else {
        active_monitor_ = vdd_.FindVirtualMonitor();
        if (!active_monitor_.found) {
            TXDR_LOG_ERR("No active TetherXDR virtual monitor.");
            return false;
        }
    }

    input_.SetTargetMonitorRect(active_monitor_.desktop_rect);

    bool dual444 = (cfg.chroma_mode == ChromaMode::DualHw444BaseY);
    if (!capture_.Initialize(active_monitor_.device_name, cfg.width, cfg.height, dual444, cfg.color_space)) {
        TXDR_LOG_ERR("DxgiCapture::Initialize failed.");
        return false;
    }

    if (!encoder_.Initialize(capture_.GetDevice(), cfg.width, cfg.height, cfg.refresh_hz, cfg.bitrate_mbps, dual444)) {
        TXDR_LOG_ERR("NVENC initialization failed: " + encoder_.LastError());
        capture_.Shutdown();
        return false;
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
    }

    streaming_active_.store(true);
    idr_requested_.store(true);
    TXDR_LOG_INFO("Streaming pipeline live (" + std::to_string(cfg.width) + "x" +
                  std::to_string(cfg.height) + "@" + std::to_string(cfg.refresh_hz) +
                  "Hz, Dual444=" + (dual444 ? "ON" : "OFF") + ")");
    return true;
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
    uint64_t lastPingUs = 0;
    uint64_t bytesWindow = 0;
    uint64_t bwWindowStartUs = MonotonicClock::NowMicros();
    const bool tracePerformance = GetEnvironmentVariableW(L"TETHERXDR_PERF_TRACE", nullptr, 0) != 0;
    uint64_t framesWindow = 0, encodeUsWindow = 0, sendUsWindow = 0;
    CapturedGpuFrame lastFrame{}; // Textures belong to the current capture pipeline.
    AppConfig streamConfig;
    bool firstFrameSent = false;
    FrameDeadlineWaiter frameWaiter;
    SteadyClock::time_point nextCaptureDeadline{};
    SteadyClock::duration framePeriod{};

    while (running_.load()) {
        if (reconnect_requested_.exchange(false) || !transport_.IsConnected()) {
            if (streaming_active_.load()) {
                StopStreamingPipeline();
                vdd_.DeactivateVirtualDisplay();
                HandleClientDisconnected();
            }
            transport_.Disconnect();

            uint64_t nowUs = MonotonicClock::NowMicros();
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
                bool usbDevicePresent = false;
                if (transport_.Connect(cfg, activeTx, &usbDevicePresent)) {
                    handshakeDeadlineUs = MonotonicClock::NowMicros() + 3000000ULL;
                    std::lock_guard<std::mutex> lk(tel_mu_);
                    telemetry_.active_transport = activeTx;
                    telemetry_.status_text = "Waiting for iPad handshake";
                } else {
                    std::lock_guard<std::mutex> lk(tel_mu_);
                    telemetry_.status_text = usbDevicePresent ? "USB device present" : "Waiting for iPad";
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

        if (reconfig_requested_.exchange(false) || !streaming_active_.load()) {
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
            if (!StartStreamingPipeline(cfg)) {
                transport_.Disconnect();
                StopStreamingPipeline();
                vdd_.DeactivateVirtualDisplay();
                HandleClientDisconnected();
                continue;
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
            std::lock_guard<std::mutex> lk(tel_mu_);
            telemetry_.bitrate_mbps = static_cast<float>(bytesWindow * 8.0 / (seconds * 1000000.0));
            if (tracePerformance) {
                const double divisor = 1000.0 * std::max<uint64_t>(1, framesWindow);
                TXDR_LOG_INFO("[perf] host_fps=" + std::to_string(framesWindow / seconds) +
                    " ipad_fps=" + std::to_string(telemetry_.fps) +
                    " encode_ms=" + std::to_string(encodeUsWindow / divisor) +
                    " send_ms=" + std::to_string(sendUsWindow / divisor) +
                    " decode_ms=" + std::to_string(telemetry_.decode_ms) +
                    " render_ms=" + std::to_string(telemetry_.render_ms) +
                    " mbps=" + std::to_string(telemetry_.bitrate_mbps));
            }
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
        // Schedule from the actual wake time. Late work skips missed slots instead
        // of encoding a burst to catch up with stale capture notifications.
        nextCaptureDeadline = SteadyClock::now() + framePeriod;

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
        DualEncodedResult enc{};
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

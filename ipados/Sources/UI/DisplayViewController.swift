import UIKit
import QuartzCore
import CoreVideo

final class TelemetryState {
    var connected: Bool = false
    var statusText: String = "Waiting for Wired Connection"
    var transportLabel: String = "USB / Wired"
    var width: UInt16 = 2420
    var height: UInt16 = 1668
    var refreshHz: UInt16 = 120
    var chromaMode: TxdrChromaMode = .yuv420
    var colorSpace: TxdrColorSpace = .displayP3Sdr
    var codec: TxdrVideoCodec = .hevc10Bit
    var isHardwareDecode: Bool = true
    var decodedFormat: String = ""
    var fps: Double = 0
    var vsyncHz: Double = 0
    var decodedFps: Double = 0
    var submittedFps: Double = 0
    var bitrateMbps: Double = 0
    var captureMs: Double = 0
    var convertMs: Double = 0
    var encodeMs: Double = 0
    var transferMs: Double = 0
    var decodeMs: Double = 0
    var queueWaitMs: Double = 0
    var renderMs: Double = 0
    var totalMs: Double { captureMs + convertMs + encodeMs + transferMs + decodeMs + queueWaitMs + renderMs }
    var targetBitrateMbps: Double = 0
    var measuredPayloadMbps: Double = 0
    var hasLinkDiagnostics = false
    var hostOutputFps: Double = 0
    var negotiatedRateMbps: UInt32 = 0
    var negotiatedRateKnown = false
    var negotiatedRateState: UInt8 = 0
    var physicalRateMbps: UInt32 = 0
    var physicalCapabilityKnown = false
    var decodedWidth: UInt16 = 0
    var decodedHeight: UInt16 = 0
    var renderedChroma444 = false
    var presentedOutputFlags: UInt16 = 0
    var presentedWidth: UInt16 = 0
    var presentedHeight: UInt16 = 0
    var verdictState: UInt8 = 0
    var verdictReasons: UInt16 = 0
    var hasCanonicalVerdict = false
}

final class DisplayViewController: UIViewController {
    private let metalTouchView = DisplayMetalTouchView()
    private let renderer = MetalVideoRenderer()
    private let decoder = DualVideoDecoderCoordinator()
    private let server = WiredStreamServer()
    private let audioPlayer = LowLatencyAudioPlayer()
    private let decodeQueue = DispatchQueue(label: "com.tetherxdr.decode", qos: .userInteractive)

    private var displayLink: CADisplayLink?
    private var hudTimer: Timer?
    private var backgroundTransition: UIBackgroundTaskIdentifier = .invalid
    private var backgroundGeneration: UInt64 = 0
    private let telemetry = TelemetryState()
    private let statsLock = NSLock()
    private var lastPixelFormat: OSType = 0
    private var presentedFramesInWindow: Int = 0
    private var decodedFramesInWindow: Int = 0
    private var submittedFramesInWindow: Int = 0
    private var queueWaitUsInWindow: UInt64 = 0
    private var vsyncCallbacksInWindow: Int = 0
    private var lastHudSampleTime: CFTimeInterval = CACurrentMediaTime()
    private var lastRenderUs: UInt32 = 0
    private var lastDecodeUs: UInt32 = 0
    private var lastTransferUs: UInt32 = 0
    private var lastVideoFrameTime: CFTimeInterval = CACurrentMediaTime()

    // UI Preferences
    private var isChinese = UserDefaults.standard.object(forKey: "TetherXDR.isChinese") as? Bool ?? true
    private var hudVisible = UserDefaults.standard.object(forKey: "TetherXDR.hudVisible") as? Bool ?? true
    private var oledProtectEnabled = UserDefaults.standard.object(forKey: "TetherXDR.oledProtectEnabled") as? Bool ?? true
    private var inputCaptureEnabled = UserDefaults.standard.object(forKey: "TetherXDR.inputCaptureEnabled") as? Bool ?? true
    private var oledIdleTimeoutSec: TimeInterval = 300 // 5 minutes idle -> pure black OLED protect
    private var isOledBlackActive: Bool = false

    // Overlay Views
    private let idleCard = UIView()
    private let idleTitleLabel = UILabel()
    private let idleSubLabel = UILabel()
    private let hudContainer = UIVisualEffectView(effect: UIBlurEffect(style: .systemUltraThinMaterialDark))
    private let hudLabel = UILabel()
    private let pillButton = UIButton(type: .system)
    private let settingsPanel = UIVisualEffectView(effect: UIBlurEffect(style: .systemThickMaterialDark))
    private var settingButtons: [Int: UIButton] = [:]
    private var settingsVisible = false

    override var prefersStatusBarHidden: Bool { true }
    override var prefersHomeIndicatorAutoHidden: Bool { true }
    override var preferredScreenEdgesDeferringSystemGestures: UIRectEdge { .all }

    override func viewDidLoad() {
        super.viewDidLoad()
        view.backgroundColor = .black
        UIApplication.shared.isIdleTimerDisabled = true
        metalTouchView.inputCaptureEnabled = inputCaptureEnabled
        metalTouchView.palmRejectionEnabled = UserDefaults.standard.object(forKey: "TetherXDR.palmRejectionEnabled") as? Bool ?? true

        setupMetalView()
        setupOverlays()
        setupBindings()
        startDisplayLink()
        startHudTimer()
        server.startListening()
        let center = NotificationCenter.default
        center.addObserver(self, selector: #selector(resumeListener), name: UIApplication.willEnterForegroundNotification, object: nil)
        center.addObserver(self, selector: #selector(suspendListener), name: UIApplication.didEnterBackgroundNotification, object: nil)
    }

    @objc private func resumeListener() {
        finishBackgroundTransition(generation: backgroundGeneration)
        metalTouchView.setInputCaptureEnabled(inputCaptureEnabled)
        displayLink?.isPaused = false
        lastHudSampleTime = CACurrentMediaTime()
        server.startListening()
    }

    @objc private func suspendListener() {
        metalTouchView.setInputCaptureEnabled(false)
        displayLink?.isPaused = true
        finishBackgroundTransition(generation: backgroundGeneration)
        backgroundGeneration &+= 1
        let generation = backgroundGeneration
        backgroundTransition = UIApplication.shared.beginBackgroundTask(withName: "Pause wired display") { [weak self] in
            self?.finishBackgroundTransition(generation: generation)
        }
        server.suspend { [weak self] in
            DispatchQueue.main.async { self?.finishBackgroundTransition(generation: generation) }
        }
        server.onConnectionStateChanged?(false, "Waiting for Windows")
    }

    private func finishBackgroundTransition(generation: UInt64) {
        guard generation == backgroundGeneration, backgroundTransition != .invalid else { return }
        let previous = backgroundTransition
        backgroundTransition = .invalid
        UIApplication.shared.endBackgroundTask(previous)
    }

    override func viewDidLayoutSubviews() {
        super.viewDidLayoutSubviews()
        metalTouchView.frame = view.bounds
        let scale = view.window?.screen.nativeScale ?? UIScreen.main.nativeScale
        renderer?.updateDrawableSize(bounds: view.bounds, scale: scale)
    }

    deinit {
        displayLink?.invalidate()
        hudTimer?.invalidate()
        server.stop()
        audioPlayer.stop()
    }

    private func setupMetalView() {
        metalTouchView.frame = view.bounds
        metalTouchView.autoresizingMask = [.flexibleWidth, .flexibleHeight]
        view.addSubview(metalTouchView)
        renderer?.attach(to: metalTouchView.metalLayer)
    }

    private func setupOverlays() {
        // Standby / Waiting Card
        idleCard.backgroundColor = UIColor(white: 0.08, alpha: 0.92)
        idleCard.layer.cornerRadius = 20
        idleCard.layer.borderWidth = 1
        idleCard.layer.borderColor = UIColor(white: 1.0, alpha: 0.14).cgColor
        idleCard.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(idleCard)

        idleTitleLabel.font = .systemFont(ofSize: 28, weight: .bold)
        idleTitleLabel.textColor = .white
        idleTitleLabel.textAlignment = .center
        idleTitleLabel.translatesAutoresizingMaskIntoConstraints = false

        idleSubLabel.font = .monospacedSystemFont(ofSize: 14, weight: .regular)
        idleSubLabel.textColor = UIColor(white: 0.78, alpha: 1.0)
        idleSubLabel.numberOfLines = 0
        idleSubLabel.textAlignment = .center
        idleSubLabel.translatesAutoresizingMaskIntoConstraints = false

        idleCard.addSubview(idleTitleLabel)
        idleCard.addSubview(idleSubLabel)

        NSLayoutConstraint.activate([
            idleCard.centerXAnchor.constraint(equalTo: view.centerXAnchor),
            idleCard.centerYAnchor.constraint(equalTo: view.centerYAnchor),
            idleCard.widthAnchor.constraint(lessThanOrEqualToConstant: 560),
            idleTitleLabel.topAnchor.constraint(equalTo: idleCard.topAnchor, constant: 28),
            idleTitleLabel.leadingAnchor.constraint(equalTo: idleCard.leadingAnchor, constant: 32),
            idleTitleLabel.trailingAnchor.constraint(equalTo: idleCard.trailingAnchor, constant: -32),
            idleSubLabel.topAnchor.constraint(equalTo: idleTitleLabel.bottomAnchor, constant: 14),
            idleSubLabel.leadingAnchor.constraint(equalTo: idleCard.leadingAnchor, constant: 32),
            idleSubLabel.trailingAnchor.constraint(equalTo: idleCard.trailingAnchor, constant: -32),
            idleSubLabel.bottomAnchor.constraint(equalTo: idleCard.bottomAnchor, constant: -28)
        ])

        // Compact Performance HUD (top-left)
        hudContainer.layer.cornerRadius = 12
        hudContainer.clipsToBounds = true
        hudContainer.layer.borderWidth = 0.5
        hudContainer.layer.borderColor = UIColor(white: 1.0, alpha: 0.18).cgColor
        hudContainer.translatesAutoresizingMaskIntoConstraints = false
        hudContainer.isUserInteractionEnabled = false
        view.addSubview(hudContainer)

        hudLabel.font = .monospacedSystemFont(ofSize: 11.5, weight: .medium)
        hudLabel.textColor = UIColor(red: 0.85, green: 0.96, blue: 1.0, alpha: 1.0)
        hudLabel.numberOfLines = 0
        hudLabel.translatesAutoresizingMaskIntoConstraints = false
        hudContainer.contentView.addSubview(hudLabel)

        NSLayoutConstraint.activate([
            hudContainer.topAnchor.constraint(equalTo: view.safeAreaLayoutGuide.topAnchor, constant: 12),
            hudContainer.leadingAnchor.constraint(equalTo: view.safeAreaLayoutGuide.leadingAnchor, constant: 14),
            hudLabel.topAnchor.constraint(equalTo: hudContainer.contentView.topAnchor, constant: 8),
            hudLabel.bottomAnchor.constraint(equalTo: hudContainer.contentView.bottomAnchor, constant: -8),
            hudLabel.leadingAnchor.constraint(equalTo: hudContainer.contentView.leadingAnchor, constant: 10),
            hudLabel.trailingAnchor.constraint(equalTo: hudContainer.contentView.trailingAnchor, constant: -10)
        ])

        // Subtle Floating Control Pill (top-right)
        pillButton.setTitle("XDR", for: .normal)
        pillButton.titleLabel?.font = .systemFont(ofSize: 12, weight: .semibold)
        pillButton.tintColor = UIColor(white: 1.0, alpha: 0.85)
        pillButton.backgroundColor = UIColor(white: 0.1, alpha: 0.55)
        pillButton.layer.cornerRadius = 14
        pillButton.layer.borderWidth = 0.5
        pillButton.layer.borderColor = UIColor(white: 1.0, alpha: 0.2).cgColor
        pillButton.translatesAutoresizingMaskIntoConstraints = false
        pillButton.addTarget(self, action: #selector(toggleSettingsPanel), for: .touchUpInside)
        view.addSubview(pillButton)

        NSLayoutConstraint.activate([
            pillButton.topAnchor.constraint(equalTo: view.safeAreaLayoutGuide.topAnchor, constant: 12),
            pillButton.trailingAnchor.constraint(equalTo: view.safeAreaLayoutGuide.trailingAnchor, constant: -14),
            pillButton.widthAnchor.constraint(equalToConstant: 52),
            pillButton.heightAnchor.constraint(equalToConstant: 28)
        ])

        // Quick Settings Drawer
        settingsPanel.layer.cornerRadius = 16
        settingsPanel.clipsToBounds = true
        settingsPanel.isHidden = true
        settingsPanel.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(settingsPanel)

        let stack = UIStackView()
        stack.axis = .vertical
        stack.spacing = 10
        stack.translatesAutoresizingMaskIntoConstraints = false
        settingsPanel.contentView.addSubview(stack)

        stack.addArrangedSubview(makeActionButton(tag: 1, title: "HUD 性能浮窗：开 / 关"))
        stack.addArrangedSubview(makeActionButton(tag: 2, title: "防误触 (Palm Rejection)：开 / 关"))
        stack.addArrangedSubview(makeActionButton(tag: 3, title: "OLED 烧屏护屏：开 / 关"))
        stack.addArrangedSubview(makeActionButton(tag: 4, title: "请求刷新关键帧 (IDR)"))
        stack.addArrangedSubview(makeActionButton(tag: 5, title: "语言切换：中文 / English"))
        stack.addArrangedSubview(makeActionButton(tag: 6, title: "Windows 输入转发"))
        stack.addArrangedSubview(makeActionButton(tag: 7, title: "恢复笔和触控"))

        NSLayoutConstraint.activate([
            settingsPanel.topAnchor.constraint(equalTo: pillButton.bottomAnchor, constant: 8),
            settingsPanel.trailingAnchor.constraint(equalTo: view.safeAreaLayoutGuide.trailingAnchor, constant: -14),
            settingsPanel.widthAnchor.constraint(equalToConstant: 250),
            stack.topAnchor.constraint(equalTo: settingsPanel.contentView.topAnchor, constant: 12),
            stack.bottomAnchor.constraint(equalTo: settingsPanel.contentView.bottomAnchor, constant: -12),
            stack.leadingAnchor.constraint(equalTo: settingsPanel.contentView.leadingAnchor, constant: 12),
            stack.trailingAnchor.constraint(equalTo: settingsPanel.contentView.trailingAnchor, constant: -12)
        ])

        refreshBooleanToggleButtons()
        refreshLocalizedTexts()
    }

    private func makeActionButton(tag: Int, title: String) -> UIButton {
        let btn = UIButton(type: .system)
        btn.tag = tag
        btn.setTitle(title, for: .normal)
        btn.titleLabel?.font = .systemFont(ofSize: 13, weight: .medium)
        btn.tintColor = .white
        btn.backgroundColor = UIColor(white: 1.0, alpha: 0.12)
        btn.layer.cornerRadius = 10
        btn.heightAnchor.constraint(equalToConstant: 36).isActive = true
        btn.addTarget(self, action: #selector(handleSettingButton(_:)), for: .touchUpInside)
        settingButtons[tag] = btn
        return btn
    }

    @objc private func toggleSettingsPanel() {
        settingsVisible.toggle()
        settingsPanel.isHidden = !settingsVisible
    }

    @objc private func handleSettingButton(_ sender: UIButton) {
        switch sender.tag {
        case 1:
            hudVisible.toggle()
            UserDefaults.standard.set(hudVisible, forKey: "TetherXDR.hudVisible")
            hudContainer.isHidden = !hudVisible
            refreshBooleanToggleButtons()
        case 2:
            metalTouchView.palmRejectionEnabled.toggle()
            UserDefaults.standard.set(metalTouchView.palmRejectionEnabled, forKey: "TetherXDR.palmRejectionEnabled")
            refreshBooleanToggleButtons()
        case 3:
            oledProtectEnabled.toggle()
            UserDefaults.standard.set(oledProtectEnabled, forKey: "TetherXDR.oledProtectEnabled")
            if !oledProtectEnabled {
                isOledBlackActive = false
                renderer?.setOledBlack(false)
            }
            refreshBooleanToggleButtons()
        case 4:
            server.sendKeyframeRequest()
        case 5:
            isChinese.toggle()
            UserDefaults.standard.set(isChinese, forKey: "TetherXDR.isChinese")
            refreshLocalizedTexts()
        case 6:
            inputCaptureEnabled.toggle()
            UserDefaults.standard.set(inputCaptureEnabled, forKey: "TetherXDR.inputCaptureEnabled")
            metalTouchView.setInputCaptureEnabled(inputCaptureEnabled)
            refreshBooleanToggleButtons()
        case 7:
            resetInputForwarding()
            toggleSettingsPanel()
        default:
            break
        }
    }

    private func resetInputForwarding() {
        metalTouchView.setInputCaptureEnabled(false)
        server.sendInputReset()
        metalTouchView.setInputCaptureEnabled(inputCaptureEnabled)
    }

    private func refreshBooleanToggleButtons() {
        func update(_ tag: Int, enabled: Bool, chinese: String, english: String) {
            guard let button = settingButtons[tag] else { return }
            let value = isChinese ? (enabled ? "开" : "关") : (enabled ? "ON" : "OFF")
            button.setTitle("\(isChinese ? chinese : english)：\(value)", for: .normal)
            button.tintColor = .white
            button.backgroundColor = enabled
                ? UIColor(red: 0.12, green: 0.42, blue: 0.24, alpha: 0.92)
                : UIColor(red: 0.52, green: 0.16, blue: 0.17, alpha: 0.92)
            button.accessibilityValue = enabled ? "On" : "Off"
        }
        update(1, enabled: hudVisible, chinese: "性能浮窗", english: "Performance HUD")
        update(2, enabled: metalTouchView.palmRejectionEnabled, chinese: "掌拒防误触", english: "Palm rejection")
        update(3, enabled: oledProtectEnabled, chinese: "OLED 护屏", english: "OLED care")
        update(6, enabled: inputCaptureEnabled, chinese: "输入转发", english: "Windows Input")
        settingButtons[7]?.setTitle(isChinese ? "恢复笔和触控" : "Recover pen and touch", for: .normal)
    }

    private func setupBindings() {
        metalTouchView.onToggleHudGesture = { [weak self] in
            guard let self else { return }
            self.hudVisible.toggle()
            UserDefaults.standard.set(self.hudVisible, forKey: "TetherXDR.hudVisible")
            self.hudContainer.isHidden = !self.hudVisible
            self.refreshBooleanToggleButtons()
        }

        metalTouchView.onPenEvent = { [weak self] ev in
            self?.wakeFromOledBlack()
            self?.server.sendPenEvent(ev)
        }

        metalTouchView.onTouchBatch = { [weak self] pts, palm in
            self?.wakeFromOledBlack()
            self?.server.sendTouchBatch(pts, palmRejected: palm)
        }

        renderer?.onFramePresented = { [weak self] renderUs, outputFlags, outputWidth, outputHeight in
            guard let self else { return }
            self.statsLock.lock()
            self.presentedFramesInWindow += 1
            self.lastRenderUs = renderUs
            self.telemetry.presentedOutputFlags = outputFlags
            self.telemetry.presentedWidth = outputWidth
            self.telemetry.presentedHeight = outputHeight
            self.statsLock.unlock()
        }

        renderer?.onFrameSubmitted = { [weak self] queueWaitUs in
            guard let self else { return }
            self.statsLock.lock()
            self.submittedFramesInWindow += 1
            self.queueWaitUsInWindow += UInt64(queueWaitUs)
            self.statsLock.unlock()
        }

        server.onConnectionStateChanged = { [weak self] connected, msg in
            DispatchQueue.main.async {
                guard let self else { return }
                self.telemetry.connected = connected
                self.telemetry.statusText = msg
                self.idleCard.isHidden = connected
                if !connected {
                    self.metalTouchView.setInputCaptureEnabled(false)
                    // Keep VideoToolbox session teardown ordered with packet decoding.
                    self.decodeQueue.async { [weak self] in
                        self?.decoder.reset()
                        self?.renderer?.reset()
                    }
                    self.audioPlayer.stop()
                    self.isOledBlackActive = false
                    self.renderer?.setOledBlack(false)
                } else {
                    self.metalTouchView.setInputCaptureEnabled(self.inputCaptureEnabled)
                }
                self.refreshLocalizedTexts()
            }
        }

        server.onSetupFailure = { [weak self] stage, code in
            DispatchQueue.main.async {
                guard let self else { return }
                let names = self.isChinese ? ["Windows", "虚拟显示驱动", "桌面捕获", "视频编码"] :
                                             ["Windows", "virtual display driver", "desktop capture", "video encoder"]
                let name = names.indices.contains(Int(stage)) ? names[Int(stage)] : "Windows"
                let detail = code == 0 ? "" : " · Code \(code)"
                self.telemetry.connected = false
                self.telemetry.statusText = self.isChinese ? "已连上 Windows · 等待\(name)\(detail)" : "Windows connected · waiting for \(name)\(detail)"
                self.idleCard.isHidden = false
                self.refreshLocalizedTexts()
            }
        }

        server.onHelloAck = { [weak self] ack in
            DispatchQueue.main.async {
                guard let self else { return }
                self.telemetry.width = ack.streamWidth
                self.telemetry.height = ack.streamHeight
                self.telemetry.refreshHz = ack.refreshHz
                self.telemetry.fps = 0
                self.telemetry.hostOutputFps = 0
                self.telemetry.hasLinkDiagnostics = false
                self.telemetry.decodedWidth = 0
                self.telemetry.decodedHeight = 0
                self.telemetry.decodedFormat = ""
                self.telemetry.negotiatedRateKnown = false
                self.telemetry.negotiatedRateState = 0
                self.telemetry.chromaMode = ack.chromaMode
                self.telemetry.colorSpace = ack.colorSpace
                self.telemetry.transportLabel = (ack.transportActive == 2) ? "Wired NIC" : "USB usbmuxd"
                self.telemetry.targetBitrateMbps = Double(ack.targetBitrateKbps) / 1000.0
            }
        }

        server.onLinkDiagnostics = { [weak self] diagnostic in
            DispatchQueue.main.async {
                guard let self else { return }
                self.telemetry.transportLabel = diagnostic.transportActive == 2 ? "Wired NIC / TXDR TCP" : "USB usbmuxd / TXDR TCP"
                self.telemetry.width = diagnostic.streamWidth
                self.telemetry.height = diagnostic.streamHeight
                self.telemetry.refreshHz = diagnostic.refreshHz
                self.telemetry.colorSpace = diagnostic.colorSpace
                self.telemetry.chromaMode = diagnostic.chromaMode
                self.telemetry.targetBitrateMbps = Double(diagnostic.targetBitrateKbps) / 1000.0
                self.telemetry.measuredPayloadMbps = Double(diagnostic.measuredPayloadKbps) / 1000.0
                self.telemetry.hasLinkDiagnostics = true
                self.telemetry.hostOutputFps = Double(diagnostic.hostOutputFps)
                self.telemetry.negotiatedRateKnown = diagnostic.negotiatedRateKnown
                self.telemetry.negotiatedRateState = diagnostic.negotiatedRateState
                self.telemetry.negotiatedRateMbps = diagnostic.linkRateMbps
                self.telemetry.physicalCapabilityKnown = diagnostic.physicalCapabilityKnown
                self.telemetry.physicalRateMbps = diagnostic.physicalRateMbps
                self.telemetry.verdictState = diagnostic.verdictState
                self.telemetry.verdictReasons = diagnostic.verdictReasons
                self.telemetry.hasCanonicalVerdict = diagnostic.hasCanonicalVerdict
                self.updateHudLabel()
            }
        }

        server.onVideoPacket = { [weak self] meta, payload, transferUs, completion in
            guard let self else {
                completion()
                return
            }
            self.decodeQueue.async {
                self.decoder.processVideoPacket(meta: meta, payload: payload, completion: completion) { baseBuf, chromaBuf, frameMeta, decodeUs in
                    self.statsLock.lock()
                    self.decodedFramesInWindow += 1
                    self.statsLock.unlock()
                    self.lastVideoFrameTime = CACurrentMediaTime()
                    if self.isOledBlackActive {
                        self.isOledBlackActive = false
                        self.renderer?.setOledBlack(false)
                    }
                    self.renderer?.submitFrame(
                        baseBuffer: baseBuf,
                        chromaBuffer: chromaBuf,
                        colorSpace: frameMeta.colorSpace,
                        chromaMode: frameMeta.chromaMode,
                        fullRange: frameMeta.flags.contains(.fullRange)
                    )
                    self.statsLock.lock()
                    self.lastDecodeUs = decodeUs
                    self.lastPixelFormat = CVPixelBufferGetPixelFormatType(baseBuf)
                    self.lastTransferUs = transferUs
                    self.telemetry.captureMs = Double(frameMeta.captureUs) / 1000.0
                    self.telemetry.convertMs = Double(frameMeta.convertUs) / 1000.0
                    self.telemetry.encodeMs = Double(frameMeta.encodeUs) / 1000.0
                    self.telemetry.transferMs = Double(transferUs) / 1000.0
                    self.telemetry.decodeMs = Double(decodeUs) / 1000.0
                    self.telemetry.bitrateMbps = Double(frameMeta.bitrateKbps) / 1000.0
                    self.telemetry.isHardwareDecode = self.decoder.isHardwareAccelerated
                    self.telemetry.colorSpace = frameMeta.colorSpace
                    self.telemetry.chromaMode = frameMeta.chromaMode
                    self.telemetry.codec = frameMeta.codec
                    self.telemetry.decodedWidth = UInt16(clamping: CVPixelBufferGetWidth(baseBuf))
                    self.telemetry.decodedHeight = UInt16(clamping: CVPixelBufferGetHeight(baseBuf))
                    self.telemetry.renderedChroma444 = chromaBuf != nil || frameMeta.chromaMode == .singleStream444
                    self.statsLock.unlock()
                }
            }
        }

        server.onAudioPacket = { [weak self] _, pcm in
            self?.audioPlayer.enqueuePCM(pcm)
        }

        server.onDisplayState = { [weak self] state in
            DispatchQueue.main.async {
                guard let self else { return }
                if state == .pcLockedOrSleep || state == .idleOledBlack {
                    if self.oledProtectEnabled {
                        self.isOledBlackActive = true
                        self.renderer?.setOledBlack(true)
                    }
                } else if state == .active {
                    self.wakeFromOledBlack()
                }
            }
        }
    }

    private func wakeFromOledBlack() {
        if isOledBlackActive {
            isOledBlackActive = false
            renderer?.setOledBlack(false)
        }
    }

    private func startDisplayLink() {
        let link = CADisplayLink(target: self, selector: #selector(onVSync))
        // Request the native ProMotion cadence on the 11-inch iPad Pro (M4).
        link.preferredFrameRateRange = CAFrameRateRange(minimum: 120, maximum: 120, preferred: 120)
        link.add(to: .main, forMode: .common)
        displayLink = link
    }

    @objc private func onVSync() {
        statsLock.lock()
        vsyncCallbacksInWindow += 1
        statsLock.unlock()
        renderer?.renderOnVSync(screen: view.window?.screen ?? UIScreen.main)
    }

    private func startHudTimer() {
        hudTimer = Timer.scheduledTimer(withTimeInterval: 0.5, repeats: true) { [weak self] _ in
            guard let self else { return }
            let now = CACurrentMediaTime()
            self.statsLock.lock()
            let elapsed = now - self.lastHudSampleTime
            let rates = MeasuredDisplayRates(
                vsyncCallbacks: self.vsyncCallbacksInWindow,
                decodedFrames: self.decodedFramesInWindow,
                submittedFrames: self.submittedFramesInWindow,
                presentedFrames: self.presentedFramesInWindow,
                elapsed: elapsed
            )
            let fps = rates.contentFps
            self.presentedFramesInWindow = 0
            self.decodedFramesInWindow = 0
            let meanQueueWaitUs = self.submittedFramesInWindow > 0
                ? UInt32(clamping: self.queueWaitUsInWindow / UInt64(self.submittedFramesInWindow))
                : 0
            self.queueWaitUsInWindow = 0
            self.submittedFramesInWindow = 0
            self.vsyncCallbacksInWindow = 0
            self.lastHudSampleTime = now
            let renderUs = self.lastRenderUs
            let pixelFormat = self.lastPixelFormat
            let decodeUs = self.lastDecodeUs
            let transferUs = self.lastTransferUs
            self.telemetry.fps = fps
            self.telemetry.vsyncHz = rates.vsyncHz
            self.telemetry.decodedFps = rates.decodedFps
            self.telemetry.submittedFps = rates.submittedFps
            self.telemetry.queueWaitMs = Double(meanQueueWaitUs) / 1000.0
            self.telemetry.renderMs = Double(renderUs) / 1000.0
            let isHw = self.telemetry.isHardwareDecode
            let outputWidth = self.telemetry.presentedWidth
            let outputHeight = self.telemetry.presentedHeight
            let outputFlags = self.telemetry.presentedOutputFlags
            self.statsLock.unlock()

            if pixelFormat != 0 {
                self.telemetry.decodedFormat = withUnsafeBytes(of: pixelFormat.bigEndian) {
                    String(decoding: $0, as: UTF8.self)
                }
            }
            if self.telemetry.connected {
                let stats = TxdrClientStats(
                    fps: Float(fps),
                    decodeUs: decodeUs,
                    renderUs: renderUs,
                    transferUs: transferUs,
                    droppedFrames: 0,
                    decoderIsHw: isHw ? 1 : 0,
                    thermalState: UInt8(ProcessInfo.processInfo.thermalState.rawValue),
                    outputFlags: outputFlags,
                    outputWidth: outputWidth,
                    outputHeight: outputHeight,
                    vsyncHz: Float(rates.vsyncHz),
                    decodedFps: Float(rates.decodedFps),
                    submittedFps: Float(rates.submittedFps),
                    lowPowerMode: ProcessInfo.processInfo.isLowPowerModeEnabled,
                    queueWaitUs: meanQueueWaitUs
                )
                self.server.sendClientStats(stats)

                // Client-side OLED burn-in safety if stream freezes/idles
                if self.oledProtectEnabled && !self.isOledBlackActive {
                    if CACurrentMediaTime() - self.lastVideoFrameTime > self.oledIdleTimeoutSec {
                        self.isOledBlackActive = true
                        self.renderer?.setOledBlack(true)
                    }
                }
            }
            self.updateHudLabel()
        }
    }

    private func refreshLocalizedTexts() {
        let native = UIScreen.main.nativeBounds
        let w = Int(max(native.width, native.height))
        let h = Int(min(native.width, native.height))
        let hz = UIScreen.main.maximumFramesPerSecond
        if isChinese {
            idleTitleLabel.text = "TetherXDR · 等待有线连接"
            idleSubLabel.text = """
            已就绪（原生 \(w)×\(h) @ \(hz)Hz · Ultra Retina XDR）
            请用支持数据传输的 USB-C 线连接 Windows 电脑并启动 TetherXDR。
            三指双击可随时开关性能悬浮窗，右上角 XDR 按钮可调整护屏与防误触。
            当前状态：\(telemetry.statusText)
            """
        } else {
            idleTitleLabel.text = "TetherXDR · Ready for Wired Link"
            idleSubLabel.text = """
            Native \(w)×\(h) @ \(hz)Hz · Ultra Retina XDR
            Connect your Windows PC with USB-C / Thunderbolt cable and launch TetherXDR.
            3-finger double-tap toggles HUD · Tap XDR pill for OLED & Palm settings.
            Status: \(telemetry.statusText)
            """
        }
        refreshBooleanToggleButtons()
        updateHudLabel()
    }

    private func updateHudLabel() {
        guard hudVisible else { return }
        if !telemetry.connected {
            hudLabel.text = isChinese ? "TetherXDR | 待机监听 :27420" : "TetherXDR | Listening :27420"
            return
        }
        let chromaStr = (telemetry.chromaMode == .dualHw444BaseY || telemetry.chromaMode == .dualHw444ChromaUV) ? "4:4:4" : "4:2:0"
        let colorStr: String
        switch telemetry.colorSpace {
        case .srgbRec709: colorStr = "sRGB"
        case .displayP3Sdr: colorStr = (telemetry.codec == .hevc10Bit || telemetry.codec == .av110Bit) ? "10-bit P3 stream" : "P3 stream"
        case .bt2020PqHdr10: colorStr = (telemetry.codec == .hevc10Bit || telemetry.codec == .av110Bit) ? "HDR10 stream" : "HDR stream"
        }
        let decTag = [telemetry.isHardwareDecode ? "HW" : "SW", telemetry.decodedFormat]
            .filter { !$0.isEmpty }.joined(separator: " ")
        let linkSource = telemetry.transportLabel.contains("Wired NIC") ? (isChinese ? "Windows 本机网卡报告" : "Windows NIC report") : (isChinese ? "Windows USB 端口报告" : "Windows USB port report")
        let linkRate: String
        if telemetry.negotiatedRateState == 2 {
            linkRate = isChinese ? "\(linkSource) ≥\(telemetry.negotiatedRateMbps) Mb/s 级 (准确值未公开)" : "\(linkSource) ≥\(telemetry.negotiatedRateMbps) Mb/s class (exact rate unavailable)"
        } else if telemetry.negotiatedRateState == 1 {
            linkRate = isChinese ? "\(linkSource) \(telemetry.negotiatedRateMbps) Mb/s" : "\(linkSource) \(telemetry.negotiatedRateMbps) Mb/s"
        } else {
            linkRate = isChinese ? "协商速率未提供" : "PHY rate unavailable"
        }
        let cableRate = telemetry.physicalCapabilityKnown ? "\(telemetry.physicalRateMbps) Mbps cable" : (isChinese ? "线材能力未知" : "Cable capability unknown")
        var verdictState = telemetry.verdictState
        var verdictReasons = telemetry.verdictReasons
        if !telemetry.hasCanonicalVerdict && telemetry.hasLinkDiagnostics {
            // Older hosts have no verdict extension. Preserve only limitations
            // directly established by their stream settings/measurements.
            let native = UIScreen.main.nativeBounds
            let nativeW = Int(max(native.width, native.height)), nativeH = Int(min(native.width, native.height))
            let streamW = Int(max(telemetry.width, telemetry.height)), streamH = Int(min(telemetry.width, telemetry.height))
            if streamW != nativeW || streamH != nativeH { verdictReasons |= 1 << 0 }
            if telemetry.refreshHz != 120 { verdictReasons |= 1 << 1 }
            if telemetry.hostOutputFps > 0 && telemetry.hostOutputFps < 114 { verdictReasons |= 1 << 2 }
            if telemetry.codec != .hevc10Bit && telemetry.codec != .av110Bit { verdictReasons |= 1 << 4 }
            if telemetry.colorSpace != .displayP3Sdr && telemetry.colorSpace != .bt2020PqHdr10 { verdictReasons |= 1 << 5 }
            if telemetry.chromaMode != .dualHw444BaseY { verdictReasons |= 1 << 6 }
            verdictState = verdictReasons == 0 ? 0 : 1
        }
        var outputLimits: [String] = []
        if verdictReasons & (1 << 0) != 0 { outputLimits.append(isChinese ? "分辨率低于原生" : "Below native resolution") }
        if verdictReasons & (1 << 1) != 0 { outputLimits.append(isChinese ? "配置刷新 \(telemetry.refreshHz)Hz（需 120Hz）" : "Configured refresh \(telemetry.refreshHz)Hz (120Hz required)") }
        if verdictReasons & (1 << 2) != 0 { outputLimits.append(isChinese ? "主机实测 \(telemetry.hostOutputFps.formatted(.number.precision(.fractionLength(0)))) FPS（需 ≥114）" : "Host measured below 114 FPS") }
        if verdictReasons & (1 << 3) != 0 { outputLimits.append(isChinese ? "iPad 已呈现 \(telemetry.fps.formatted(.number.precision(.fractionLength(0)))) FPS（需 ≥114）" : "iPad presented below 114 FPS") }
        if verdictReasons & (1 << 4) != 0 { outputLimits.append(isChinese ? "未确认 10-bit 解码" : "10-bit decode not confirmed") }
        if verdictReasons & (1 << 5) != 0 { outputLimits.append(isChinese ? "未确认 P3/宽色域元数据" : "P3/wide-gamut metadata not confirmed") }
        if verdictReasons & (1 << 6) != 0 { outputLimits.append(isChinese ? "未确认完整双流 4:4:4 呈现" : "Complete dual-stream 4:4:4 presentation not confirmed") }
        if verdictReasons & (1 << 7) != 0 { outputLimits.append(isChinese ? "协商链路速率低于目标码率" : "Negotiated link rate below target bitrate") }
        let outputStatus = verdictState == 0
            ? (isChinese ? "输出状态：证据不足" : "Output status: insufficient evidence")
            : verdictState == 2
                ? (isChinese ? "完全输出：原生分辨率 · 120Hz · ≥114 FPS · 10-bit P3/宽色域元数据 · 双流 4:4:4 已呈现；面板扫描与色准未测" : "Full output: native resolution · 120Hz · ≥114 FPS · 10-bit P3/wide-gamut metadata · dual-stream 4:4:4 presented; panel scanout and calibration not measured")
                : "\(isChinese ? "限制输出" : "Limited output"): \(outputLimits.joined(separator: " / "))"

        if isChinese {
            hudLabel.text = String(
                format: "TXDR v1 · 同步 %.0f Hz · 实测内容 %.0f FPS (主机 %.0f)\n输出 %dx%d %@ %@ | %@ 实测 %.1f Mbps (目标 %.0f)\n%@ · %@ | 解码 %@\n%@\n采集 %.1f | 转换 %.1f | 编码 %.1f | 传输 %.1f | 解码 %.1f | 排队 %.1f | 渲染 %.1f | 总 %.1f ms",
                telemetry.vsyncHz, telemetry.fps, telemetry.hostOutputFps, telemetry.width, telemetry.height, colorStr, chromaStr,
                telemetry.transportLabel, telemetry.hasLinkDiagnostics ? telemetry.measuredPayloadMbps : telemetry.bitrateMbps, telemetry.targetBitrateMbps,
                linkRate, cableRate, decTag, outputStatus,
                telemetry.captureMs, telemetry.convertMs, telemetry.encodeMs,
                telemetry.transferMs, telemetry.decodeMs, telemetry.queueWaitMs, telemetry.renderMs, telemetry.totalMs
            )
        } else {
            hudLabel.text = String(
                format: "TXDR v1 · VSync %.0f Hz · Measured content %.0f FPS (host %.0f)\nOutput %dx%d %@ %@ | %@ measured %.1f Mbps (target %.0f)\n%@ · %@ | Decoder %@\n%@\nCap %.1f | Conv %.1f | Enc %.1f | Net %.1f | Dec %.1f | Queue %.1f | Ren %.1f | Tot %.1f ms",
                telemetry.vsyncHz, telemetry.fps, telemetry.hostOutputFps, telemetry.width, telemetry.height, colorStr, chromaStr,
                telemetry.transportLabel, telemetry.hasLinkDiagnostics ? telemetry.measuredPayloadMbps : telemetry.bitrateMbps, telemetry.targetBitrateMbps,
                linkRate, cableRate, decTag, outputStatus,
                telemetry.captureMs, telemetry.convertMs, telemetry.encodeMs,
                telemetry.transferMs, telemetry.decodeMs, telemetry.queueWaitMs, telemetry.renderMs, telemetry.totalMs
            )
        }
    }
}

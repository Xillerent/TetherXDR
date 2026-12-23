import UIKit
import GameController
import SwiftUI
import QuartzCore
import CoreVideo
import MetalKit
import WebRTC

/// The video track and HelloAck can arrive in either order. Keep the configured
/// cadence independent of the adaptive FPS sampled for the performance HUD.
struct WebRTCDisplayCadence {
    var negotiated: UInt16?
    func framesPerSecond(requested: Int, maximum: Int) -> Int {
        let rate = Int(negotiated ?? 0)
        return max(1, min(maximum, rate > 0 ? rate : (requested > 0 ? requested : maximum)))
    }
    // RTCMTLVideoView tests !metalView.isPaused in renderFrame. A manual
    // draw() cannot recover a frame that WebRTC discarded before queuing.
    @MainActor
    func apply(to view: MTKView, requested: Int, maximum: Int, hasTrack: Bool,
               visible: Bool, suspended: Bool) {
        let rate = framesPerSecond(requested: requested, maximum: maximum)
        if view.preferredFramesPerSecond != rate { view.preferredFramesPerSecond = rate }
        let paused = suspended || !visible || !hasTrack
        if view.isPaused != paused { view.isPaused = paused }
    }
}

/// Counts frames delivered to RTCMTLVideoView while preserving its native renderer.
private final class CountingRTCVideoRenderer: NSObject, RTCVideoRenderer {
    private let target: RTCVideoRenderer
    private let onFrameReceived: () -> Void
    private let timestampLock = NSLock()
    private var lastImmediateTimestampNs: Int64 = 0

    init(target: RTCVideoRenderer, onFrameReceived: @escaping () -> Void) {
        self.target = target
        self.onFrameReceived = onFrameReceived
    }

    func setSize(_ size: CGSize) { target.setSize(size) }

    func renderFrame(_ frame: RTCVideoFrame?) {
        guard let frame else { return }
        guard frame.timeStampNs <= 0 else {
            target.renderFrame(frame)
            // Publish the frame to RTCMTLVideoView before announcing its arrival.
            // The display-link draw can run as soon as this callback returns; doing
            // this in the opposite order could draw the previous frame and charge
            // its present time to the new frame.
            onFrameReceived()
            return
        }
        // Immediate playout can give every decoded frame a zero render timestamp.
        // RTCMTLVideoView uses the timestamp to identify an already-drawn frame.
        timestampLock.lock()
        let timestampNs = max(Int64(clamping: DispatchTime.now().uptimeNanoseconds),
                              lastImmediateTimestampNs + 1)
        lastImmediateTimestampNs = timestampNs
        timestampLock.unlock()
        let immediateFrame = RTCVideoFrame(buffer: frame.buffer, rotation: frame.rotation, timeStampNs: timestampNs)
        immediateFrame.timeStamp = frame.timeStamp
        target.renderFrame(immediateFrame)
        onFrameReceived()
    }
}

/// Keeps RTCMTLVideoView's delegate in place and counts its drawable presents.
private final class RTCMTLDrawablePresentationProxy: NSObject, MTKViewDelegate {
    weak var forwarder: MTKViewDelegate?
    private let lock = NSLock()
    private var generation: UInt64 = 0
    private var receivedFrameSequence: UInt64 = 0
    private var receivedFrameTime: CFTimeInterval = 0
    private var observedFrameSequence: UInt64 = 0
    private var isVisible = false
    private var onPresented: ((UInt64, UInt32?) -> Void)?

    func activate(generation: UInt64, onPresented: @escaping (UInt64, UInt32?) -> Void) {
        lock.lock()
        self.generation = generation
        receivedFrameSequence = 0
        receivedFrameTime = 0
        observedFrameSequence = 0
        self.onPresented = onPresented
        lock.unlock()
    }

    func didReceiveFrame(sequence: UInt64, receivedAt: CFTimeInterval, generation: UInt64) {
        lock.lock()
        if self.generation == generation {
            receivedFrameSequence = sequence
            receivedFrameTime = receivedAt
        }
        lock.unlock()
    }

    func setVisible(_ visible: Bool) {
        lock.lock()
        isVisible = visible
        lock.unlock()
    }

    func deactivate(generation: UInt64) {
        lock.lock()
        self.generation = generation
        onPresented = nil
        lock.unlock()
    }

    func draw(in view: MTKView) {
        // Metal exposes actual drawable presentation timestamps on the device.
        #if !targetEnvironment(simulator)
        lock.lock()
        let token = generation
        let sequence = receivedFrameSequence
        let receivedAt = receivedFrameTime
        let shouldObserve = isVisible && view.window != nil && onPresented != nil && sequence > observedFrameSequence
        lock.unlock()
        if shouldObserve, view.currentRenderPassDescriptor != nil, let drawable = view.currentDrawable {
            lock.lock()
            // Claim only the frame whose timestamp we snapshotted above. If a
            // newer frame arrived while acquiring the drawable, leave it pending
            // for the next draw instead of attributing this present to it.
            let stillCurrent = generation == token && isVisible && view.window != nil &&
                onPresented != nil && receivedFrameSequence == sequence && sequence > observedFrameSequence
            if stillCurrent { observedFrameSequence = sequence }
            lock.unlock()
            guard stillCurrent else {
                forwarder?.draw(in: view)
                return
            }
            drawable.addPresentedHandler { [weak self] presented in
                guard let self else { return }
                self.lock.lock()
                let callback = self.generation == token ? self.onPresented : nil
                self.lock.unlock()
                let elapsed = presented.presentedTime - receivedAt
                let micros = elapsed >= 0 && elapsed < 2 ? UInt32(elapsed * 1_000_000) : nil
                callback?(token, micros)
            }
        }
        #endif
        forwarder?.draw(in: view)
    }

    func mtkView(_ view: MTKView, drawableSizeWillChange size: CGSize) {
        forwarder?.mtkView(view, drawableSizeWillChange: size)
    }
}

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
    var webRTCPresentationMeasured = false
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
    var adaptationState: TxdrWebRTCAdaptationState?
    var adaptiveSendFPS: UInt8?
    var tcpRoundTripMs: Double?
    var tcpRetransmitPercent: Double?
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

final class DisplayViewController: UIViewController, UIGestureRecognizerDelegate, CAMetalDisplayLinkDelegate {
    private let metalTouchView = DisplayMetalTouchView()
    private let renderer = MetalVideoRenderer()
    private let decoder = DualVideoDecoderCoordinator()
    private let server = WiredStreamServer()
    private let webRTC = WebRTCRemoteClient()
    private let webRTCVideoView = RTCMTLVideoView(frame: .zero)
    private var webRTCVideoTrack: RTCVideoTrack?
    private var webRTCVideoRenderer: CountingRTCVideoRenderer?
    private var webRTCMetalView: MTKView?
    private var webRTCDisplayCadence = WebRTCDisplayCadence()
    private var webRTCDrawableProxy: RTCMTLDrawablePresentationProxy?
    private var webRTCPresentationGeneration: UInt64 = 0
    private var webRTCReceivedFrameSequence: UInt64 = 0
    /// Runtime-only A/B switch. The stable RTCMTL path remains the default.
    private var webRTCLowLatencyMode = false
    private let webRTCDrawRequestLock = NSLock()
    private var webRTCDrawRequestPending = false
    private let audioPlayer = LowLatencyAudioPlayer()
    private let decodeQueue = DispatchQueue(label: "com.tetherxdr.decode", qos: .userInteractive)

    private var displayLink: CADisplayLink?
    private var wiredDisplayLink: CAMetalDisplayLink?
    private var displayLinksSuspended = false
    private var hudTimer: Timer?
    private var backgroundTransition: UIBackgroundTaskIdentifier = .invalid
    private var backgroundGeneration: UInt64 = 0
    private let telemetry = TelemetryState()
    private let statsLock = NSLock()
    // Decoder and renderer only mutate this snapshot while holding statsLock.
    // UIKit's telemetry object stays on the main thread.
    private let mediaSnapshot = TelemetryState()
    private var pendingVideoStats = false
    private var pendingOutputStats = false
    private var lastDecodedID: UInt32?
    private var missingFrames: UInt32 = 0
    private var mediaEpoch: UInt64 = 0
    private var lastPixelFormat: OSType = 0
    private var presentedFramesInWindow: Int = 0
    private var webRTCFramesInWindow: Int = 0
    private var webRTCObservedPresentation = false
    private var webRTCPresentationUsInWindow: UInt64 = 0
    private var webRTCPresentationSamplesInWindow: UInt64 = 0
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
    private var appearance = XDRAppAppearance.load()
    private var pencilCursorSettings = PencilCursorSettings.load()
    private var isChinese = UserDefaults.standard.object(forKey: "TetherXDR.isChinese") as? Bool ?? true
    private var hudVisible = UserDefaults.standard.object(forKey: "TetherXDR.hudVisible") as? Bool ?? true
    private var hudMetrics = PerformanceHUDSettings.load()
    private var oledProtectEnabled = UserDefaults.standard.object(forKey: "TetherXDR.oledProtectEnabled") as? Bool ?? true
    private var inputCaptureEnabled = UserDefaults.standard.object(forKey: "TetherXDR.inputCaptureEnabled") as? Bool ?? true
    private var followsSystemGlass = UserDefaults.standard.object(forKey: "TetherXDR.followsSystemGlass") as? Bool ?? true
    private var glassTransparency = UserDefaults.standard.object(forKey: "TetherXDR.glassTransparency") as? Float ?? 0.65
    private var lightweightStreamOverlays = UserDefaults.standard.bool(forKey: "TetherXDR.lightweightStreamOverlays")
    private var zbrushMaskEnabled = UserDefaults.standard.bool(forKey: "TetherXDR.zbrushMaskEnabled")
    private var zBrushPressurePercent: Int = {
        let saved = UserDefaults.standard.integer(forKey: "TetherXDR.zBrushPressurePercent")
        return TxdrPenModifierFlags.zBrushPressureRange.contains(saved)
            ? saved : TxdrPenModifierFlags.defaultZBrushPressurePercent
    }()
    private var virtualKeyboardLayout = VirtualKeyboardLayout.load()
    private var gameProfiles = GameMappingProfiles.load()
    private var gameMappingLayout: GameMappingLayout { gameProfiles.activeLayout }
    private var gameControlsEnabled = UserDefaults.standard.bool(forKey: "TetherXDR.gameControlsEnabled")
    private var gameTouchClickEnabled = UserDefaults.standard.object(forKey: "TetherXDR.gameTouchClickEnabled") as? Bool
        ?? UserDefaults.standard.bool(forKey: "TetherXDR.gameControlsEnabled")
    private var virtualKeyboardSceneActive = false
    private var hostSupportsVirtualKeyboard = false
    private var hostSupportsInputText = false
    private var displayPairingKey: String {
        connectionPreferences.webRTC || connectionPreferences.wireless ? connectionPreferences.key : ""
    }
    private var startupDisplayPending = false
    private var hostSupportsDisplayTargets = false
    private var hostSupportsMouseInput = false
    private var hostSupportsMouseButtonOnly = false
    private var hostSupportsMouseSideButtons = false
    private var hostSupportsMouseRelative = false
    private var hostSupportsMouseRecenter = false
    private var mouseRecenterTimeout: DispatchWorkItem?
    private var hostSupportsMouseMode = false
    private var peripheralsEnabled = UserDefaults.standard.bool(forKey: MobilePeripheralInput.preference)
    private let peripherals = MobilePeripheralInput()
    private var keys = PeripheralKeys()
    private var pointerPreferences = PointerPreferences.load()
    private var supportsCursorPresentation = false
    private var lastCursorPresentation: CursorPresentation?
    private var lockPointer = false
    override var prefersPointerLocked: Bool { lockPointer }

    private var mouseModeSettings = MouseModeSettings.load()
    private var lastMouseModeSent: Bool?
    private var supportsMouseMode: Bool {
        hostSupportsMouseMode && hostSupportsMouseButtonOnly && hostSupportsMouseRelative
    }
    private var mouseModeRequested: Bool { mouseModeSettings.isEnabled && supportsMouseMode }
    private var editingMouseButtons = false
    private var keyboardHostLocked = false
    private var desktopCapturePaused = false
    private var hostInputPaused: Bool { keyboardHostLocked || desktopCapturePaused }
    private var editingKeyboardPosition = false
    private var editingGameControls = false
    private var customGestureBindings = CustomGestureBindings.load()
    private var customGestureRecognizers: [CustomGestureID: UITapGestureRecognizer] = [:]
    private var manuallyDisconnected = UserDefaults.standard.bool(forKey: "TetherXDR.manuallyDisconnected")
    private var connectionPreferences = ConnectionPreferences.load()
    private var wiredBitrateMbps = TxdrWiredBitrate.load()
    private var wiredPortSettings = WiredPortSettings.load()
    private var wirelessContentSize: CGSize?
    private var activeDisplayTarget: TxdrDisplayTargetStatus?
    private var displayPickerState: DisplayTargetPickerState?
    private weak var displayPickerController: UIViewController?
    private var displayRequestID: UInt32 = 0
    private var pendingDisplayRequest: UInt32?
    private var displayRequestTimeout: DispatchWorkItem?
    private var waitingForDisplaySnapshot = false
    private var activeTransport: UInt8 = 0
    private var awaitingDisconnect = false
    private var disconnectMessage: String?
    private var oledIdleTimeoutSec: TimeInterval = 300 // 5 minutes idle -> pure black OLED protect
    private var isOledBlackActive: Bool = false
    private var hostRequestedOledBlack: Bool = false

    // Overlay Views
    private let keyboardOverlay = VirtualKeyboardOverlay(frame: .zero)
    private let gameControlsOverlay = GameControlsOverlay(frame: .zero)
    private let mouseModeOverlay = MouseModeOverlay(frame: .zero)
    private let deviceKeyboard = DeviceKeyboardBar(frame: .zero)
    private let keyboardEditDone = UIButton(type: .system)
    private let gameEditDone = UIButton(type: .system)
    private let idleCard = GlassSurfaceView(radius: 26)
    private let idleTitleLabel = UILabel()
    private let idleSubLabel = UILabel()
    private let hudContainer = GlassSurfaceView(radius: 20)
    private let hudLabel = UILabel()
    private let pillButton = UIButton(type: .system)
    private let pillSurface = GlassSurfaceView(radius: 16, capsule: true)
    private let hudPositionEditor = GlassSurfaceView(radius: 24)
    private let hudPositionHint = UILabel()
    private let hudPositionReset = UIButton(type: .system)
    private let hudPositionDone = UIButton(type: .system)
    private var editorTopConstraint: NSLayoutConstraint?
    private var editorBottomConstraint: NSLayoutConstraint?
    private var editingHudPosition = false
    private var pillPosition = FloatingOverlayPosition.load("XDRPosition", fallback: .topRight)
    private var hudPosition = FloatingOverlayPosition.load("hudPosition", fallback: .topLeft)
    private var dragStart: FloatingOverlayPosition?

    override var prefersStatusBarHidden: Bool { true }
    override var prefersHomeIndicatorAutoHidden: Bool { true }
    override var preferredScreenEdgesDeferringSystemGestures: UIRectEdge { .all }

    override func viewDidLoad() {
        super.viewDidLoad()
        server.setWiredBitrate(wiredBitrateMbps)
        view.backgroundColor = .black
        UIApplication.shared.isIdleTimerDisabled = true
        metalTouchView.pencilCursorSettings = pencilCursorSettings
        metalTouchView.palmRejectionEnabled = UserDefaults.standard.object(forKey: "TetherXDR.palmRejectionEnabled") as? Bool ?? true
        metalTouchView.ctrlPencilMaskEnabled = zbrushMaskEnabled
        metalTouchView.zBrushPressurePercent = zBrushPressurePercent
        metalTouchView.gameTouchClickEnabled = gameControlsEnabled && gameTouchClickEnabled

        // Older builds allowed both switches but always showed the game overlay first.
        if gameControlsEnabled && virtualKeyboardLayout.isEnabled {
            virtualKeyboardLayout.isEnabled = false
            virtualKeyboardLayout.save()
        }
        setupMetalView()
        setupOverlays()
        setupVirtualKeyboard()
        setupGameControls()
        setupMouseMode()
        setupDeviceKeyboard()
        setupBindings()
        setupPeripherals()
        startDisplayLink()
        startHudTimer()
        NotificationCenter.default.addObserver(self, selector: #selector(updateGlassAppearance),
                                               name: UIAccessibility.reduceTransparencyStatusDidChangeNotification,
                                               object: nil)
    }

    func resumeListener() {
        finishBackgroundTransition(generation: backgroundGeneration)
        updateInputForwarding()
        displayLinksSuspended = false
        updateDisplayLinks()
        lastHudSampleTime = CACurrentMediaTime()
        if !manuallyDisconnected { startSelectedConnection() }
    }

    func suspendListener() {
        setVirtualKeyboardSceneActive(false)
        metalTouchView.setInputCaptureEnabled(false)
        displayLinksSuspended = true
        updateDisplayLinks()
        guard !manuallyDisconnected || awaitingDisconnect else { return }
        finishBackgroundTransition(generation: backgroundGeneration)
        backgroundGeneration &+= 1
        let generation = backgroundGeneration
        backgroundTransition = UIApplication.shared.beginBackgroundTask(withName: "Pause TetherXDR display") { [weak self] in
            self?.finishBackgroundTransition(generation: generation)
        }
        guard !manuallyDisconnected else { return }
        if connectionPreferences.webRTC {
            webRTC.suspend()
            finishBackgroundTransition(generation: generation)
        } else {
            server.suspend { [weak self] in
                DispatchQueue.main.async { self?.finishBackgroundTransition(generation: generation) }
            }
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
        let bounds = view.bounds
        let scale = view.window?.screen.nativeScale ?? UIScreen.main.nativeScale
        if let size = activeDisplayTarget?.presentationSize(in: bounds.size, nativeScale: scale) {
            metalTouchView.frame = CGRect(x: bounds.midX - size.width / 2, y: bounds.midY - size.height / 2,
                                          width: size.width, height: size.height)
        } else if let size = wirelessContentSize, bounds.width > 0, bounds.height > 0 {
            let fit = min(bounds.width / size.width, bounds.height / size.height)
            let width = size.width * fit
            let height = size.height * fit
            metalTouchView.frame = CGRect(x: bounds.midX - width / 2, y: bounds.midY - height / 2,
                                          width: width, height: height)
        } else {
            metalTouchView.frame = bounds
        }
        webRTCVideoView.frame = metalTouchView.frame
        metalTouchView.pencilCursorOverlay.frame = metalTouchView.frame
        updateWebRTCVideoVisibility()
        renderer?.updateDrawableSize(bounds: metalTouchView.bounds, scale: scale)
        layoutFloatingOverlays()
    }

    deinit {
        displayLink?.invalidate()
        wiredDisplayLink?.invalidate()
        hudTimer?.invalidate()
        server.stop()
        webRTC.disconnect()
        audioPlayer.stop()
    }

    private func setupMetalView() {
        webRTCVideoView.frame = view.bounds
        webRTCVideoView.autoresizingMask = [.flexibleWidth, .flexibleHeight]
        webRTCVideoView.videoContentMode = .scaleAspectFit
        webRTCVideoView.isHidden = true
        installWebRTCMetalViewObserver()
        metalTouchView.frame = view.bounds
        metalTouchView.autoresizingMask = [.flexibleWidth, .flexibleHeight]
        view.addSubview(metalTouchView)
        webRTCVideoView.isUserInteractionEnabled = false
        view.insertSubview(webRTCVideoView, aboveSubview: metalTouchView)
        metalTouchView.pencilCursorOverlay.frame = metalTouchView.frame
        view.insertSubview(metalTouchView.pencilCursorOverlay, aboveSubview: webRTCVideoView)
        renderer?.attach(to: metalTouchView.metalLayer)
        // Disjoint touch counts avoid recognizer failure chains and added latency.
        // Root-level recognizers also see touches over the waiting card and overlays.
        for gesture in CustomGestureID.allCases {
            let tap = UITapGestureRecognizer(target: self, action: #selector(handleCustomGesture(_:)))
            tap.numberOfTouchesRequired = gesture.touchCount
            tap.numberOfTapsRequired = 2
            tap.allowedTouchTypes = [NSNumber(value: UITouch.TouchType.direct.rawValue)]
            tap.delegate = self
            tap.cancelsTouchesInView = false
            tap.delaysTouchesBegan = false
            tap.delaysTouchesEnded = false
            tap.isEnabled = customGestureBindings[gesture].isEnabled
            view.addGestureRecognizer(tap)
            customGestureRecognizers[gesture] = tap
        }
    }

    func gestureRecognizer(_ gestureRecognizer: UIGestureRecognizer, shouldReceive touch: UITouch) -> Bool {
        guard !editingKeyboardPosition, !editingGameControls, !metalTouchView.mouseTrackpadEnabled else { return false }
        guard let hitView = touch.view else { return true }
        return hitView !== keyboardOverlay && !hitView.isDescendant(of: keyboardOverlay) &&
               hitView !== gameControlsOverlay && !hitView.isDescendant(of: gameControlsOverlay) &&
               hitView !== deviceKeyboard && !hitView.isDescendant(of: deviceKeyboard)
    }

    private func setupVirtualKeyboard() {
        keyboardOverlay.frame = view.bounds
        keyboardOverlay.autoresizingMask = [.flexibleWidth, .flexibleHeight]
        keyboardOverlay.onKeysChanged = { [weak self] usages in
            self?.sendKeyboardState(usages)
            if !usages.isEmpty { self?.wakeFromOledBlack() }
        }
        keyboardOverlay.onLayoutChanged = { [weak self] layout in
            self?.virtualKeyboardLayout = layout
            layout.save()
        }
        view.insertSubview(keyboardOverlay, aboveSubview: metalTouchView.pencilCursorOverlay)
        keyboardOverlay.apply(layout: virtualKeyboardLayout, chinese: isChinese)

        var configuration = UIButton.Configuration.filled()
        configuration.cornerStyle = .capsule
        configuration.title = isChinese ? "完成按键布局" : "Done Arranging Keys"
        configuration.contentInsets = NSDirectionalEdgeInsets(top: 12, leading: 18, bottom: 12, trailing: 18)
        keyboardEditDone.configuration = configuration
        keyboardEditDone.translatesAutoresizingMaskIntoConstraints = false
        keyboardEditDone.isHidden = true
        keyboardEditDone.addTarget(self, action: #selector(finishEditingKeyboardPosition), for: .touchUpInside)
        view.addSubview(keyboardEditDone)
        NSLayoutConstraint.activate([
            keyboardEditDone.topAnchor.constraint(equalTo: view.safeAreaLayoutGuide.topAnchor, constant: 12),
            keyboardEditDone.centerXAnchor.constraint(equalTo: view.centerXAnchor)
        ])
        updateVirtualKeyboard()
    }

    private func setupGameControls() {
        gameControlsOverlay.frame = view.bounds
        gameControlsOverlay.autoresizingMask = [.flexibleWidth, .flexibleHeight]
        gameControlsOverlay.onKeysChanged = { [weak self] usages in
            self?.sendKeyboardState(usages)
            if !usages.isEmpty { self?.wakeFromOledBlack() }
        }
        gameControlsOverlay.onMouseChanged = { [weak self] buttons in
            guard let self, self.hostSupportsMouseButtonOnly else { return }
            self.wakeFromOledBlack()
            self.metalTouchView.sendVirtualMouseButtons(buttons)
        }
        gameControlsOverlay.onLayoutChanged = { [weak self] layout in
            guard let self else { return }
            self.gameProfiles.activeLayout = layout
            self.gameProfiles.save()
        }
        view.insertSubview(gameControlsOverlay, aboveSubview: keyboardOverlay)
        gameControlsOverlay.apply(layout: gameMappingLayout, chinese: isChinese)
        var config = UIButton.Configuration.filled()
        config.cornerStyle = .capsule
        config.title = isChinese ? "完成游戏布局" : "Done Game Layout"
        config.contentInsets = NSDirectionalEdgeInsets(top: 12, leading: 18, bottom: 12, trailing: 18)
        gameEditDone.configuration = config
        gameEditDone.translatesAutoresizingMaskIntoConstraints = false
        gameEditDone.isHidden = true
        gameEditDone.addTarget(self, action: #selector(finishEditingGameControls), for: .touchUpInside)
        view.addSubview(gameEditDone)
        NSLayoutConstraint.activate([
            gameEditDone.topAnchor.constraint(equalTo: view.safeAreaLayoutGuide.topAnchor, constant: 12),
            gameEditDone.centerXAnchor.constraint(equalTo: view.centerXAnchor)
        ])
        updateGameControls()
    }

    private func updateGameControls() {
        metalTouchView.gameTouchClickEnabled = gameControlsEnabled && gameTouchClickEnabled
        metalTouchView.gameMappingTouchEnabled = gameControlsEnabled
        metalTouchView.gameRelativeMouseEnabled = hostSupportsMouseRelative
        let canSend = gameControlsEnabled && !mouseModeRequested && virtualKeyboardSceneActive && hostSupportsVirtualKeyboard &&
            !hostInputPaused && deviceKeyboard.isHidden && pendingDisplayRequest == nil &&
            !waitingForDisplaySnapshot && telemetry.connected && inputCaptureEnabled && !manuallyDisconnected &&
            !editingHudPosition && !editingKeyboardPosition && !editingGameControls
        gameControlsOverlay.setInputEnabled(canSend)
        gameControlsOverlay.isHidden = !gameControlsEnabled || (!canSend && !editingGameControls)
    }

    private func setGameControlsEnabled(_ enabled: Bool) {
        guard gameControlsEnabled != enabled, !enabled || !virtualKeyboardLayout.isEnabled else { return }
        keyboardOverlay.releaseAll()
        gameControlsOverlay.releaseAll()
        gameControlsEnabled = enabled
        UserDefaults.standard.set(enabled, forKey: "TetherXDR.gameControlsEnabled")
        if enabled {
            gameTouchClickEnabled = true
            UserDefaults.standard.set(true, forKey: "TetherXDR.gameTouchClickEnabled")
        }
        metalTouchView.gameTouchClickEnabled = enabled && gameTouchClickEnabled
        if !enabled && editingGameControls { finishEditingGameControls() }
        updateVirtualKeyboard()
        updateGameControls()
    }

    private func editGameControls() {
        guard gameControlsEnabled, !gameMappingLayout.controls.isEmpty else { return }
        editingGameControls = true
        gameEditDone.isHidden = false
        gameControlsOverlay.setEditing(true)
        view.bringSubviewToFront(gameControlsOverlay)
        view.bringSubviewToFront(gameEditDone)
        updateInputForwarding()
    }

    @objc private func finishEditingGameControls() {
        editingGameControls = false
        gameEditDone.isHidden = true
        gameControlsOverlay.setEditing(false)
        view.insertSubview(gameControlsOverlay, aboveSubview: keyboardOverlay)
        updateInputForwarding()
    }

    func setVirtualKeyboardSceneActive(_ active: Bool) {
        if !active { deviceKeyboard.close() }
        virtualKeyboardSceneActive = active
        guard isViewLoaded else { return }
        if !active {
            keyboardOverlay.releaseAll()
            gameControlsOverlay.releaseAll()
            mouseModeOverlay.releaseAll()
            releasePhysicalKeys()
            refreshPeripherals(suspend: true)
            metalTouchView.setInputCaptureEnabled(false)
            if telemetry.connected && !manuallyDisconnected { sendInputReset() }
        }
        updateInputForwarding()
    }

    private func updateVirtualKeyboard() {
        let canSend = !gameControlsEnabled && !mouseModeRequested && virtualKeyboardLayout.isEnabled &&
            virtualKeyboardSceneActive && hostSupportsVirtualKeyboard && !hostInputPaused &&
            deviceKeyboard.isHidden && pendingDisplayRequest == nil && !waitingForDisplaySnapshot &&
            telemetry.connected && inputCaptureEnabled && !manuallyDisconnected &&
            !editingHudPosition && !editingKeyboardPosition
        keyboardOverlay.setInputEnabled(canSend)
        keyboardOverlay.isHidden = gameControlsEnabled || !virtualKeyboardLayout.isEnabled || (!canSend && !editingKeyboardPosition)
        updateGameControls()
        updateMouseMode()
        refreshPeripherals()
    }

    private func resetRemoteMouse() {
        guard telemetry.connected, !manuallyDisconnected, !hostInputPaused, hostSupportsMouseRecenter,
              supportsMouseMode, mouseModeSettings.isEnabled, metalTouchView.mouseTrackpadEnabled else { return }
        mouseRecenterTimeout?.cancel()
        let timeout = DispatchWorkItem { [weak self] in self?.showMouseRecenterResult(nil) }
        mouseRecenterTimeout = timeout
        if connectionPreferences.webRTC { webRTC.sendMouseRecenter() } else { server.sendMouseRecenter() }
        DispatchQueue.main.asyncAfter(deadline: .now() + 4, execute: timeout)
    }

    private func mouseRecenterText(_ zh: String, _ en: String) -> String { isChinese ? zh : en }

    private func showMouseRecenterResult(_ status: UInt8?) {
        mouseRecenterTimeout?.cancel()
        mouseRecenterTimeout = nil
        let message: String
        switch status {
        case 0:
            if presentedViewController != nil { dismiss(animated: true) }
            return
        case 1: message = mouseRecenterText("鼠标重置不可用", "Mouse reset unavailable")
        case 2: message = mouseRecenterText("鼠标移动失败", "Mouse movement failed")
        case 3: message = mouseRecenterText("鼠标已居中，系统光标隐藏", "Mouse centered; system cursor is hidden")
        default: message = mouseRecenterText("鼠标重置未确认", "Mouse reset not confirmed")
        }
        let alert = UIAlertController(title: message, message: nil, preferredStyle: .alert)
        alert.addAction(UIAlertAction(title: mouseRecenterText("确定", "OK"), style: .default))
        let presenter = presentedViewController ?? self
        if !(presenter is UIAlertController) { presenter.present(alert, animated: true) }
    }

    private func setupMouseMode() {

        mouseModeOverlay.frame = view.bounds
        mouseModeOverlay.autoresizingMask = [.flexibleWidth, .flexibleHeight]
        mouseModeOverlay.localize(chinese: isChinese)
        mouseModeOverlay.applySettings(mouseModeSettings)
        metalTouchView.mouseTrackpadSensitivity = mouseModeSettings.sensitivity
        mouseModeOverlay.onButtonsChanged = { [weak self] buttons in
            guard let self else { return }
            self.metalTouchView.sendVirtualMouseButtons(buttons)
            if buttons != 0 { self.wakeFromOledBlack() }
        }
        mouseModeOverlay.onWheel = { [weak self] delta in
            guard let self, self.metalTouchView.mouseTrackpadEnabled else { return }
            self.wakeFromOledBlack()
            if self.connectionPreferences.webRTC { self.webRTC.sendMouseWheel(delta) }
            else { self.server.sendMouseWheel(delta) }
        }
        mouseModeOverlay.onFinishEditing = { [weak self] in self?.finishMouseButtonEditing() }
        view.insertSubview(mouseModeOverlay, aboveSubview: gameControlsOverlay)
    }

    private func startMouseButtonEditing() {
        guard !mouseModeOverlay.isHidden, !editingMouseButtons else { return }
        editingMouseButtons = true
        mouseModeOverlay.setEditing(true)
        view.bringSubviewToFront(mouseModeOverlay)
        updateInputForwarding()
    }

    private func finishMouseButtonEditing() {
        editingMouseButtons = false
        mouseModeOverlay.setEditing(false)
        view.insertSubview(mouseModeOverlay, aboveSubview: gameControlsOverlay)
        updateInputForwarding()
    }

    private func updateMouseMode() {
        let canSend = supportsMouseMode &&
            metalTouchView.mouseInputEnabled && virtualKeyboardSceneActive && !awaitingDisconnect
        let active = mouseModeRequested && canSend
        if !active {
            mouseModeOverlay.releaseAll()
            if editingMouseButtons {
                editingMouseButtons = false
                mouseModeOverlay.setEditing(false)
                view.insertSubview(mouseModeOverlay, aboveSubview: gameControlsOverlay)
            }
        }
        mouseModeOverlay.isHidden = !active
        metalTouchView.mouseTrackpadEnabled = active
        guard canSend else {
            lastMouseModeSent = nil
            return
        }
        setHostMouseMode(active || ownsPointer)
    }

    private func setHostMouseMode(_ active: Bool) {
        // Reuse pixel-accurate movement inside the selected display, without
        // enabling the on-screen trackpad overlay or Windows mouse acceleration.
        guard lastMouseModeSent != active else { return }
        if connectionPreferences.webRTC { webRTC.sendMouseMode(active) }
        else { server.sendMouseMode(active) }
        lastMouseModeSent = active
    }

    private var canUseDeviceKeyboard: Bool {
        virtualKeyboardSceneActive && hostSupportsInputText && telemetry.connected && !hostInputPaused &&
            pendingDisplayRequest == nil && !waitingForDisplaySnapshot && !awaitingDisconnect
    }

    private func setupDeviceKeyboard() {
        deviceKeyboard.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(deviceKeyboard)
        let guide = view.safeAreaLayoutGuide
        let preferredWidth = deviceKeyboard.widthAnchor.constraint(equalToConstant: 710)
        preferredWidth.priority = .defaultHigh
        NSLayoutConstraint.activate([
            preferredWidth,
            deviceKeyboard.centerXAnchor.constraint(equalTo: guide.centerXAnchor),
            deviceKeyboard.leadingAnchor.constraint(greaterThanOrEqualTo: guide.leadingAnchor, constant: 12),
            deviceKeyboard.trailingAnchor.constraint(lessThanOrEqualTo: guide.trailingAnchor, constant: -12),
            deviceKeyboard.bottomAnchor.constraint(equalTo: view.keyboardLayoutGuide.topAnchor, constant: -8)
        ])
        deviceKeyboard.onClose = { [weak self] in self?.closeDeviceKeyboard() }
        deviceKeyboard.onSendText = { [weak self] text, completion in
            guard let self, self.canUseDeviceKeyboard else {
                completion(false)
                return
            }
            self.wakeFromOledBlack()
            self.sendText(text, completion: completion)
        }
        deviceKeyboard.onEnter = { [weak self] in
            guard let self, self.canUseDeviceKeyboard else { return }
            self.wakeFromOledBlack()
            self.sendKeyboardState([0x28])
            self.sendKeyboardState([])
        }
    }

    private func showDeviceKeyboard() {
        guard canUseDeviceKeyboard else { return }
        wakeFromOledBlack()
        keyboardOverlay.releaseAll()
        view.bringSubviewToFront(deviceKeyboard)
        deviceKeyboard.open(chinese: isChinese)
        updateVirtualKeyboard()
    }

    private func closeDeviceKeyboard() {
        if !deviceKeyboard.isHidden {
            deviceKeyboard.close()
            updateVirtualKeyboard()
        }
    }

    private func editKeyboardPosition() {
        guard !gameControlsEnabled, virtualKeyboardLayout.isEnabled, !virtualKeyboardLayout.buttons.isEmpty else { return }
        editingKeyboardPosition = true
        keyboardEditDone.configuration?.title = isChinese ? "完成按键布局" : "Done Arranging Keys"
        keyboardEditDone.isHidden = false
        view.bringSubviewToFront(keyboardOverlay)
        view.bringSubviewToFront(keyboardEditDone)
        keyboardOverlay.setEditing(true)
        updateInputForwarding()
    }

    @objc private func finishEditingKeyboardPosition() {
        editingKeyboardPosition = false
        keyboardEditDone.isHidden = true
        keyboardOverlay.setEditing(false)
        view.insertSubview(keyboardOverlay, aboveSubview: metalTouchView.pencilCursorOverlay)
        updateInputForwarding()
    }

    private func setupOverlays() {
        // Standby / Waiting Card
        idleCard.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(idleCard)

        idleTitleLabel.font = .systemFont(ofSize: 28, weight: .bold)
        idleTitleLabel.textColor = .label
        idleTitleLabel.textAlignment = .center
        idleTitleLabel.translatesAutoresizingMaskIntoConstraints = false

        idleSubLabel.font = .monospacedSystemFont(ofSize: 14, weight: .regular)
        idleSubLabel.textColor = .secondaryLabel
        idleSubLabel.numberOfLines = 0
        idleSubLabel.textAlignment = .center
        idleSubLabel.translatesAutoresizingMaskIntoConstraints = false

        idleCard.contentView.addSubview(idleTitleLabel)
        idleCard.contentView.addSubview(idleSubLabel)

        NSLayoutConstraint.activate([
            idleCard.centerXAnchor.constraint(equalTo: view.centerXAnchor),
            idleCard.centerYAnchor.constraint(equalTo: view.centerYAnchor),
            idleCard.widthAnchor.constraint(lessThanOrEqualToConstant: 560),
            idleCard.leadingAnchor.constraint(greaterThanOrEqualTo: view.safeAreaLayoutGuide.leadingAnchor, constant: 14),
            idleCard.trailingAnchor.constraint(lessThanOrEqualTo: view.safeAreaLayoutGuide.trailingAnchor, constant: -14),
            idleTitleLabel.topAnchor.constraint(equalTo: idleCard.topAnchor, constant: 28),
            idleTitleLabel.leadingAnchor.constraint(equalTo: idleCard.leadingAnchor, constant: 32),
            idleTitleLabel.trailingAnchor.constraint(equalTo: idleCard.trailingAnchor, constant: -32),
            idleSubLabel.topAnchor.constraint(equalTo: idleTitleLabel.bottomAnchor, constant: 14),
            idleSubLabel.leadingAnchor.constraint(equalTo: idleCard.leadingAnchor, constant: 32),
            idleSubLabel.trailingAnchor.constraint(equalTo: idleCard.trailingAnchor, constant: -32),
            idleSubLabel.bottomAnchor.constraint(equalTo: idleCard.bottomAnchor, constant: -28)
        ])

        // The HUD passes input through except while its position is being edited.
        hudContainer.layer.cornerRadius = 20
        hudContainer.layer.cornerCurve = .continuous
        hudContainer.isUserInteractionEnabled = false
        hudContainer.isHidden = !hudVisible
        view.addSubview(hudContainer)

        hudLabel.font = .monospacedSystemFont(ofSize: 11.5, weight: .medium)
        hudLabel.textColor = .label
        hudLabel.numberOfLines = 0
        hudLabel.lineBreakMode = .byCharWrapping
        hudLabel.translatesAutoresizingMaskIntoConstraints = false
        hudContainer.contentView.addSubview(hudLabel)
        NSLayoutConstraint.activate([
            hudLabel.topAnchor.constraint(equalTo: hudContainer.contentView.topAnchor, constant: 10),
            hudLabel.bottomAnchor.constraint(equalTo: hudContainer.contentView.bottomAnchor, constant: -10),
            hudLabel.leadingAnchor.constraint(equalTo: hudContainer.contentView.leadingAnchor, constant: 14),
            hudLabel.trailingAnchor.constraint(equalTo: hudContainer.contentView.trailingAnchor, constant: -14)
        ])

        pillButton.setTitle("XDR", for: .normal)
        pillButton.titleLabel?.font = .systemFont(ofSize: 12, weight: .semibold)
        pillButton.tintColor = .label
        pillSurface.isUserInteractionEnabled = false
        pillSurface.frame = pillButton.bounds
        pillSurface.autoresizingMask = [.flexibleWidth, .flexibleHeight]
        pillButton.insertSubview(pillSurface, at: 0)
        pillButton.accessibilityIdentifier = "xdrMenu"
        pillButton.addTarget(self, action: #selector(showXDRMenu), for: .touchUpInside)
        view.addSubview(pillButton)

        for overlay in [pillButton as UIView, hudContainer] {
            let pan = UIPanGestureRecognizer(target: self, action: #selector(dragOverlay(_:)))
            pan.allowedTouchTypes = [UITouch.TouchType.direct, .pencil, .indirectPointer].map {
                NSNumber(value: $0.rawValue)
            }
            overlay.addGestureRecognizer(pan)
        }

        hudPositionEditor.isHidden = true
        hudPositionEditor.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(hudPositionEditor)

        hudPositionHint.font = .systemFont(ofSize: 14, weight: .medium)
        hudPositionHint.textColor = .label
        hudPositionHint.numberOfLines = 0
        for button in [hudPositionReset, hudPositionDone] {
            button.tintColor = .systemBlue
            button.titleLabel?.font = .systemFont(ofSize: 14, weight: .semibold)
            button.setContentCompressionResistancePriority(.required, for: .horizontal)
            button.heightAnchor.constraint(greaterThanOrEqualToConstant: 44).isActive = true
        }
        hudPositionReset.addTarget(self, action: #selector(resetHudPosition), for: .touchUpInside)
        hudPositionDone.addTarget(self, action: #selector(finishEditingHudPosition), for: .touchUpInside)
        let editControls = UIStackView(arrangedSubviews: [hudPositionHint, hudPositionReset, hudPositionDone])
        editControls.alignment = .center
        editControls.spacing = 16
        editControls.translatesAutoresizingMaskIntoConstraints = false
        hudPositionEditor.contentView.addSubview(editControls)
        let guide = view.safeAreaLayoutGuide
        editorTopConstraint = hudPositionEditor.topAnchor.constraint(equalTo: guide.topAnchor, constant: 12)
        editorBottomConstraint = hudPositionEditor.bottomAnchor.constraint(equalTo: guide.bottomAnchor, constant: -12)
        editorBottomConstraint?.isActive = true
        NSLayoutConstraint.activate([
            hudPositionEditor.centerXAnchor.constraint(equalTo: guide.centerXAnchor),
            hudPositionEditor.leadingAnchor.constraint(greaterThanOrEqualTo: guide.leadingAnchor, constant: 14),
            hudPositionEditor.trailingAnchor.constraint(lessThanOrEqualTo: guide.trailingAnchor, constant: -14),
            editControls.topAnchor.constraint(equalTo: hudPositionEditor.contentView.topAnchor, constant: 2),
            editControls.bottomAnchor.constraint(equalTo: hudPositionEditor.contentView.bottomAnchor, constant: -2),
            editControls.leadingAnchor.constraint(equalTo: hudPositionEditor.contentView.leadingAnchor, constant: 16),
            editControls.trailingAnchor.constraint(equalTo: hudPositionEditor.contentView.trailingAnchor, constant: -16)
        ])

        refreshLocalizedTexts()
    }

    private var floatingBounds: CGRect {
        view.bounds.inset(by: view.safeAreaInsets).insetBy(dx: 14, dy: 12)
    }

    private func layoutFloatingOverlays() {
        let area = floatingBounds
        guard area.width > 28, area.height > 30 else { return }
        pillButton.frame = pillPosition.frame(size: CGSize(width: 52, height: 30), in: area)
        if !hudContainer.isHidden {
            let labelSize = hudLabel.sizeThatFits(CGSize(width: area.width - 28, height: .greatestFiniteMagnitude))
            let size = CGSize(width: min(ceil(labelSize.width) + 28, area.width),
                              height: min(ceil(labelSize.height) + 20, area.height))
            hudContainer.frame = hudPosition.frame(size: size, in: area)
            if editingHudPosition {
                let editorAtTop = hudContainer.frame.midY > area.midY
                if editorTopConstraint?.isActive != editorAtTop {
                    editorTopConstraint?.isActive = false
                    editorBottomConstraint?.isActive = false
                    (editorAtTop ? editorTopConstraint : editorBottomConstraint)?.isActive = true
                }
            }
        }
    }

    @objc private func dragOverlay(_ gesture: UIPanGestureRecognizer) {
        guard let overlay = gesture.view else { return }
        let isPill = overlay === pillButton
        switch gesture.state {
        case .began:
            dragStart = isPill ? pillPosition : hudPosition
        case .changed, .ended, .cancelled:
            guard let start = dragStart else { return }
            let position = gesture.state == .cancelled ? start :
                start.moved(by: gesture.translation(in: view), size: overlay.bounds.size, in: floatingBounds)
            if isPill {
                pillPosition = position
            } else {
                hudPosition = position
            }
            layoutFloatingOverlays()
            if gesture.state != .changed {
                dragStart = nil
                position.save(isPill ? "XDRPosition" : "hudPosition")
            }
        default:
            break
        }
    }

    private func editHudPosition() {
        editingHudPosition = true
        hudPositionEditor.isHidden = false
        hudContainer.isUserInteractionEnabled = true
        hudContainer.layer.borderWidth = 1.5
        hudContainer.layer.borderColor = UIColor(red: 0.40, green: 0.78, blue: 1, alpha: 1).cgColor
        view.bringSubviewToFront(hudContainer)
        view.bringSubviewToFront(hudPositionEditor)
        updateInputForwarding()
        updateHudVisibility()
    }

    @objc private func resetHudPosition() {
        hudPosition = .topLeft
        hudPosition.save("hudPosition")
        layoutFloatingOverlays()
    }

    @objc private func finishEditingHudPosition() {
        editingHudPosition = false
        hudPositionEditor.isHidden = true
        hudContainer.isUserInteractionEnabled = false
        hudContainer.layer.borderWidth = 0
        view.bringSubviewToFront(pillButton)
        updateInputForwarding()
        updateHudVisibility()
    }

    private func updateInputForwarding() {
        metalTouchView.setMouseInputEnabled(virtualKeyboardSceneActive && inputCaptureEnabled && telemetry.connected &&
                                            hostSupportsMouseInput &&
                                            !hostInputPaused && !manuallyDisconnected && !editingHudPosition &&
                                            !editingKeyboardPosition && !editingGameControls && pendingDisplayRequest == nil &&
                                            !waitingForDisplaySnapshot)
        metalTouchView.setInputCaptureEnabled(virtualKeyboardSceneActive && inputCaptureEnabled && telemetry.connected && !editingMouseButtons &&
                                             !hostInputPaused && !manuallyDisconnected && !editingHudPosition && !editingKeyboardPosition && !editingGameControls &&
                                             pendingDisplayRequest == nil && !waitingForDisplaySnapshot)
        updateVirtualKeyboard()
        updateGameControls()
    }

    private func resetInputForwarding() {
        guard telemetry.connected, !manuallyDisconnected else { return }
        refreshPeripherals(suspend: true)
        keyboardOverlay.releaseAll()
        gameControlsOverlay.releaseAll()
        mouseModeOverlay.releaseAll()
        lastMouseModeSent = nil
        metalTouchView.setInputCaptureEnabled(false)
        sendInputReset()
        updateInputForwarding()
    }

    private func toggleHud() {
        guard !editingHudPosition else { return }
        hudVisible.toggle()
        UserDefaults.standard.set(hudVisible, forKey: "TetherXDR.hudVisible")
        updateHudVisibility()
    }

    private func updateHudVisibility() {
        updateHudLabel()
    }

    private func refreshOverlayLabels() {
        pillButton.accessibilityHint = isChinese ? "拖动可移动按钮" : "Drag to move"
        hudPositionHint.text = isChinese ? "拖动性能浮窗调整位置" : "Drag the HUD to move it"
        hudPositionReset.setTitle(isChinese ? "恢复默认" : "Reset", for: .normal)
        hudPositionDone.setTitle(isChinese ? "完成" : "Done", for: .normal)
    }

    @objc private func updateGlassAppearance() {
        let transparency = followsSystemGlass ? nil : min(max(glassTransparency, 0), 1)
        let liveStreamGlass = !telemetry.connected || !lightweightStreamOverlays
        for surface in [pillSurface, hudContainer] {
            surface.applyAppearance(transparency: transparency, liveMaterial: liveStreamGlass)
        }
        mouseModeOverlay.applyAppearance(transparency: transparency, liveMaterial: liveStreamGlass)
        for surface in [idleCard, hudPositionEditor] {
            surface.applyAppearance(transparency: transparency)
        }
    }

    private func showSettings() {
        keyboardOverlay.releaseAll()
        gameControlsOverlay.releaseAll()
        mouseModeOverlay.releaseAll()
        let values = XDRSettingsValues(appearance: appearance,
                                       pencilCursor: pencilCursorSettings,
                                       followsSystemGlass: followsSystemGlass,
                                       glassTransparency: glassTransparency,
                                       hudVisible: hudVisible,
                                       hudMetrics: hudMetrics,
                                       oledProtectEnabled: oledProtectEnabled,
                                       lowLatencyPCMAudio: PCMAudioPreference.load(),
                                       lightweightStreamOverlays: lightweightStreamOverlays,
                                       inputCaptureEnabled: inputCaptureEnabled,
                                       peripheralControl: peripheralsEnabled,
                                       peripheralPointer: pointerPreferences,
                                       palmRejectionEnabled: metalTouchView.palmRejectionEnabled,
                                       zbrushMaskEnabled: zbrushMaskEnabled,
                                       zBrushPressurePercent: zBrushPressurePercent,
                                       customGestureBindings: customGestureBindings,
                                       virtualKeyboardLayout: virtualKeyboardLayout,
                                       gameControlsEnabled: gameControlsEnabled,
                                       gameTouchClickEnabled: gameTouchClickEnabled,
                                       gameProfiles: gameProfiles,
                                       mouseMode: mouseModeSettings,
                                       wiredPortSettings: wiredPortSettings,
                                       wiredBitrateMbps: wiredBitrateMbps)
        let form = XDRSettingsView(chinese: isChinese,
                                   keyboardNeedsHostUpdate: telemetry.connected && !hostSupportsVirtualKeyboard,
                                   mouseNeedsHostUpdate: telemetry.connected &&
                                       (!hostSupportsMouseSideButtons || !hostSupportsMouseRelative),
                                   mouseModeNeedsHostUpdate: telemetry.connected && !supportsMouseMode,
                                   canArrangeMouseButtons: supportsMouseMode && telemetry.connected && !hostInputPaused,
                                   canResetPencil: telemetry.connected && !manuallyDisconnected,
                                   canResetMouse: telemetry.connected && !manuallyDisconnected && !hostInputPaused && hostSupportsMouseRecenter && supportsMouseMode,
                                   values: values, onChange: { [weak self] latest in
            self?.applySettings(latest)
        }, onAction: { [weak self] action in
            guard let self else { return }
            switch action {
            case .editHudPosition:
                self.dismiss(animated: true) { [weak self] in self?.editHudPosition() }
            case .editGamePosition:
                self.dismiss(animated: true) { [weak self] in self?.editGameControls() }
            case .editKeyboardPosition:
                self.dismiss(animated: true) { [weak self] in self?.editKeyboardPosition() }
            case .editMouseButtonPositions:
                self.dismiss(animated: true) { [weak self] in self?.startMouseButtonEditing() }
            case let .editKeyboardButton(id, updateSettings):
                self.showKeyboardButtonEditor(id, updateSettings: updateSettings)
            case .requestKeyframe:
                self.sendKeyframeRequest()
            case .resetMouse:
                self.resetRemoteMouse()
            case .resetPencil:
                self.dismiss(animated: true) { [weak self] in self?.resetInputForwarding() }
            case .switchLanguage:
                self.isChinese.toggle()
                UserDefaults.standard.set(self.isChinese, forKey: "TetherXDR.isChinese")
                self.refreshLocalizedTexts()
                self.keyboardOverlay.apply(layout: self.virtualKeyboardLayout, chinese: self.isChinese)
                self.gameControlsOverlay.apply(layout: self.gameMappingLayout, chinese: self.isChinese)
                self.dismiss(animated: true)
            case .close:
                self.dismiss(animated: true)
            }
        })
        let sheet = UIHostingController(rootView: form)
        sheet.modalPresentationStyle = .formSheet
        sheet.preferredContentSize = CGSize(width: 580, height: 680)
        present(sheet, animated: true)
    }

    private func showKeyboardButtonEditor(_ id: UUID?, updateSettings: @escaping (VirtualKeyboardLayout) -> Void) {
        guard let settings = presentedViewController, settings.presentedViewController == nil else { return }
        keyboardOverlay.releaseAll()
        let editorView = VirtualKeyboardButtonEditor(layout: virtualKeyboardLayout, buttonID: id, chinese: isChinese,
            onSave: { [weak self, weak settings] revised in
                self?.applyKeyboardLayout(revised)
                updateSettings(revised)
                settings?.presentedViewController?.dismiss(animated: true)
            },
            onCancel: { [weak settings] in settings?.presentedViewController?.dismiss(animated: true) })
        let editor = UIHostingController(rootView: editorView)
        editor.modalPresentationStyle = .overFullScreen
        editor.view.backgroundColor = .systemGroupedBackground
        settings.present(editor, animated: true)
    }

    private func applyKeyboardLayout(_ proposed: VirtualKeyboardLayout) {
        var layout = proposed.sanitized
        if gameControlsEnabled { layout.isEnabled = false }
        guard virtualKeyboardLayout != layout else { return }
        virtualKeyboardLayout = layout
        virtualKeyboardLayout.save()
        keyboardOverlay.apply(layout: layout, chinese: isChinese)
        updateVirtualKeyboard()
    }

    private func applySettings(_ values: XDRSettingsValues) {
        let defaults = UserDefaults.standard
        if pointerPreferences != values.peripheralPointer {
            pointerPreferences = values.peripheralPointer
            pointerPreferences.save(to: defaults)
            peripherals.sensitivity = pointerPreferences.sensitivity
        }
        if peripheralsEnabled != values.peripheralControl {
            peripheralsEnabled = values.peripheralControl
            defaults.set(peripheralsEnabled, forKey: MobilePeripheralInput.preference)
            refreshPeripherals()
        }
        if mouseModeSettings != values.mouseMode {
            let modeChanged = mouseModeSettings.isEnabled != values.mouseMode.isEnabled
            mouseModeSettings = values.mouseMode
            mouseModeSettings.save(to: defaults)
            mouseModeOverlay.applySettings(mouseModeSettings)
            metalTouchView.mouseTrackpadSensitivity = mouseModeSettings.sensitivity
            if modeChanged {
                if mouseModeSettings.isEnabled { wakeFromOledBlack() }
                updateInputForwarding()
            }
        }
        if PCMAudioPreference.load(from: defaults) != values.lowLatencyPCMAudio {
            defaults.set(values.lowLatencyPCMAudio, forKey: PCMAudioPreference.key)
            server.setPCMAudioRequested(values.lowLatencyPCMAudio)
        }
        if wiredBitrateMbps != values.wiredBitrateMbps,
           values.wiredBitrateMbps == 0 || TxdrWiredBitrate.range.contains(values.wiredBitrateMbps) {
            wiredBitrateMbps = values.wiredBitrateMbps
            TxdrWiredBitrate.save(wiredBitrateMbps)
            server.setWiredBitrate(wiredBitrateMbps)
        }
        if wiredPortSettings != values.wiredPortSettings {
            wiredPortSettings = values.wiredPortSettings
            wiredPortSettings.save(to: defaults)
            if !connectionPreferences.wireless && !connectionPreferences.webRTC {
                server.startListening(settings: wiredPortSettings, rebind: true)
            }
        }
        if appearance != values.appearance {
            appearance = values.appearance
            appearance.save(to: defaults)
            appearance.apply(to: view.window)
        }
        if pencilCursorSettings != values.pencilCursor {
            pencilCursorSettings = values.pencilCursor
            pencilCursorSettings.save(to: defaults)
            metalTouchView.pencilCursorSettings = pencilCursorSettings
        }
        if !values.gameControlsEnabled { setGameControlsEnabled(false) }
        applyKeyboardLayout(values.virtualKeyboardLayout)
        if values.gameControlsEnabled { setGameControlsEnabled(true) }
        if gameTouchClickEnabled != values.gameTouchClickEnabled {
            gameTouchClickEnabled = values.gameTouchClickEnabled
            defaults.set(gameTouchClickEnabled, forKey: "TetherXDR.gameTouchClickEnabled")
        }
        metalTouchView.gameTouchClickEnabled = gameControlsEnabled && gameTouchClickEnabled
        if gameProfiles != values.gameProfiles {
            gameProfiles = values.gameProfiles
            gameProfiles.save()
            gameControlsOverlay.apply(layout: gameMappingLayout, chinese: isChinese)
            updateGameControls()
        }
        if customGestureBindings != values.customGestureBindings {
            customGestureBindings = values.customGestureBindings
            customGestureBindings.save(to: defaults)
            for gesture in CustomGestureID.allCases {
                customGestureRecognizers[gesture]?.isEnabled = customGestureBindings[gesture].isEnabled
            }
        }
        if followsSystemGlass != values.followsSystemGlass || glassTransparency != values.glassTransparency {
            followsSystemGlass = values.followsSystemGlass
            glassTransparency = values.glassTransparency
            defaults.set(values.followsSystemGlass, forKey: "TetherXDR.followsSystemGlass")
            defaults.set(values.glassTransparency, forKey: "TetherXDR.glassTransparency")
            updateGlassAppearance()
        }
        if lightweightStreamOverlays != values.lightweightStreamOverlays {
            lightweightStreamOverlays = values.lightweightStreamOverlays
            defaults.set(lightweightStreamOverlays, forKey: "TetherXDR.lightweightStreamOverlays")
            updateGlassAppearance()
        }
        if hudMetrics != values.hudMetrics {
            hudMetrics = values.hudMetrics
            hudMetrics.save(to: defaults)
            updateHudVisibility()
        }
        if hudVisible != values.hudVisible { toggleHud() }
        if oledProtectEnabled != values.oledProtectEnabled {
            oledProtectEnabled = values.oledProtectEnabled
            defaults.set(oledProtectEnabled, forKey: "TetherXDR.oledProtectEnabled")
            if !oledProtectEnabled { wakeFromOledBlack() }
        }
        if inputCaptureEnabled != values.inputCaptureEnabled {
            inputCaptureEnabled = values.inputCaptureEnabled
            defaults.set(inputCaptureEnabled, forKey: "TetherXDR.inputCaptureEnabled")
            updateInputForwarding()
        }
        if metalTouchView.palmRejectionEnabled != values.palmRejectionEnabled {
            metalTouchView.palmRejectionEnabled = values.palmRejectionEnabled
            defaults.set(values.palmRejectionEnabled, forKey: "TetherXDR.palmRejectionEnabled")
        }
        if zbrushMaskEnabled != values.zbrushMaskEnabled {
            zbrushMaskEnabled = values.zbrushMaskEnabled
            defaults.set(zbrushMaskEnabled, forKey: "TetherXDR.zbrushMaskEnabled")
            metalTouchView.ctrlPencilMaskEnabled = zbrushMaskEnabled
        }
        if zBrushPressurePercent != values.zBrushPressurePercent {
            zBrushPressurePercent = values.zBrushPressurePercent
            defaults.set(zBrushPressurePercent, forKey: "TetherXDR.zBrushPressurePercent")
            metalTouchView.zBrushPressurePercent = zBrushPressurePercent
        }
    }

    @objc private func handleCustomGesture(_ recognizer: UITapGestureRecognizer) {
        guard let gesture = customGestureRecognizers.first(where: { $0.value === recognizer })?.key else { return }
        switch customGestureBindings[gesture].action {
        case .toggleHUD:
            toggleHud()
        case .openSettings:
            guard presentedViewController == nil else { return }
            showSettings()
        case .requestKeyframe:
            // This local action is intentionally a no-op while waiting or manually disconnected.
            guard telemetry.connected, !manuallyDisconnected else { return }
            sendKeyframeRequest()
        case .toggleOLEDProtection:
            oledProtectEnabled.toggle()
            UserDefaults.standard.set(oledProtectEnabled, forKey: "TetherXDR.oledProtectEnabled")
            if !oledProtectEnabled { wakeFromOledBlack() }
        }
    }

    @objc private func showXDRMenu() {
        guard !editingHudPosition, !editingKeyboardPosition, !editingGameControls,
              !editingMouseButtons, presentedViewController == nil else { return }
        closeDeviceKeyboard()
        keyboardOverlay.releaseAll()
        mouseModeOverlay.releaseAll()
        typealias Item = XDRMenuController.Item
        let appInfo = Item(title: isChinese ? "软件信息" : "About TetherXDR", icon: "info.circle") { [weak self] in
            self?.showAppInformation()
        }
        let settings = Item(title: isChinese ? "设置" : "Settings", icon: "gearshape", opensPage: true) { [weak self] in
            self?.showSettings()
        }
        let connection = Item(title: isChinese ? "连接与画质" : "Connection and Quality",
                              icon: "wifi", enabled: !awaitingDisconnect, opensPage: true) { [weak self] in
            self?.showConnectionPreferences()
        }
        let presentationMode = Item(
            title: isChinese
                ? "WebRTC 呈现：\(webRTCLowLatencyMode ? "低延迟" : "标准")"
                : "WebRTC Presentation: \(webRTCLowLatencyMode ? "Low Latency" : "Standard")",
            icon: "speedometer", enabled: connectionPreferences.webRTC) { [weak self] in
                self?.setWebRTCLowLatencyMode(!(self?.webRTCLowLatencyMode ?? false))
            }
        let recoverInput = Item(title: isChinese ? "重置笔光标与触控" : "Reset Pencil Cursor and Touch", icon: "pencil",
                                enabled: telemetry.connected && !manuallyDisconnected) { [weak self] in
            self?.resetInputForwarding()
        }
        let nativeKeyboard = Item(title: isChinese ? "唤起设备键盘" : "Show Device Keyboard", icon: "keyboard",
                                  enabled: canUseDeviceKeyboard) { [weak self] in
            self?.showDeviceKeyboard()
        }
        let screen = Item(title: isChinese ? "切换操控屏幕" : "Switch Controlled Display",
                          icon: "rectangle.on.rectangle",
                          enabled: !awaitingDisconnect, opensPage: true) { [weak self] in
            self?.showDisplayTargetPicker()
        }
        let menu = XDRMenuController(items: [nativeKeyboard, screen, connection, presentationMode, settings, recoverInput,
                                             appInfo, connectionAction()])
        menu.popoverPresentationController?.sourceView = pillButton
        menu.popoverPresentationController?.sourceRect = pillButton.bounds
        present(menu, animated: true)
    }

    private func showDisplayTargetPicker() {
        guard !awaitingDisconnect else { return }
        let state = DisplayTargetPickerState()
        state.isConnected = telemetry.connected
        state.supportsDisplayTargets = hostSupportsDisplayTargets
        state.connectionStatus = localizedConnectionStatus
        state.active = activeDisplayTarget
        let host = DisplayDefaults.hostKey(pairingKey: displayPairingKey, targets: [])
        state.savedDefaults = DisplayDefaults.entries()
        state.currentHost = host
        state.canSaveDefault = false
        state.defaultID = host.flatMap { DisplayDefaults.load($0) }
        displayPickerState = state
        let form = DisplayTargetPicker(state: state, chinese: isChinese, onDefault: { [weak self, weak state] id in
            guard let self, let state, let host = DisplayDefaults.hostKey(pairingKey: self.displayPairingKey,
                                                                  targets: state.targets ?? []) else { return }
            DisplayDefaults.save(id, host: host)
            state.defaultID = id
            state.savedDefaults = DisplayDefaults.entries()
        }, onRemoveDefault: { [weak self, weak state] host in
            DisplayDefaults.save(nil, host: host)
            state?.savedDefaults = DisplayDefaults.entries()
            if let self, let state, let current = DisplayDefaults.hostKey(pairingKey: self.displayPairingKey,
                                                                targets: state.targets ?? []) {
                state.defaultID = DisplayDefaults.load(current)
            }
        }, onRefresh: { [weak self] in
            self?.refreshDisplayTargets()
        }, onSelect: { [weak self] selection in
            self?.selectDisplayTarget(selection)
        }, onReconnect: { [weak self] in
            self?.recoverExtendedDisplay()
        }, onClose: { [weak self] in
            self?.displayPickerController?.dismiss(animated: true)
        })
        let controller = UIHostingController(rootView: form)
        displayPickerController = controller
        controller.modalPresentationStyle = .formSheet
        controller.preferredContentSize = CGSize(width: 590, height: 620)
        present(controller, animated: true)
        if telemetry.connected && hostSupportsDisplayTargets { refreshDisplayTargets() }
    }

    private func refreshDisplayTargets() {
        guard telemetry.connected, hostSupportsDisplayTargets,
              let state = displayPickerState, pendingDisplayRequest == nil else { return }
        state.targets = nil
        state.timedOut = false
        state.error = nil
        displayRequestTimeout?.cancel()
        let timeout = DispatchWorkItem { [weak state] in
            guard let state, state.targets == nil else { return }
            state.timedOut = true
        }
        displayRequestTimeout = timeout
        DispatchQueue.main.asyncAfter(deadline: .now() + 5, execute: timeout)
        requestDisplayTargets()
    }

    private func selectDisplayTarget(_ selection: TxdrDisplaySelection) {
        startupDisplayPending = false
        if selection.id.isEmpty && (!telemetry.connected || !hostSupportsDisplayTargets) {
            recoverExtendedDisplay()
            return
        }
        guard telemetry.connected, !hostInputPaused, !waitingForDisplaySnapshot,
              hostSupportsDisplayTargets,
              pendingDisplayRequest == nil else { return }
        let state = displayPickerState
        displayRequestID &+= 1
        if displayRequestID == 0 { displayRequestID = 1 }
        let request = displayRequestID
        pendingDisplayRequest = request
        state?.pending = true
        state?.timedOut = false
        state?.error = nil
        updateInputForwarding()
        sendInputReset()
        wakeFromOledBlack()
        if connectionPreferences.webRTC { webRTC.selectDisplayTarget(selection, requestID: request) }
        else { server.selectDisplayTarget(selection, requestID: request) }
        displayRequestTimeout?.cancel()
        let timeout = DispatchWorkItem { [weak self, weak state] in
            guard let self, self.pendingDisplayRequest == request else { return }
            self.pendingDisplayRequest = nil
            self.waitingForDisplaySnapshot = false
            self.updateInputForwarding()
            state?.pending = false
            state?.timedOut = true
            self.requestDisplayTargets()
        }
        displayRequestTimeout = timeout
        DispatchQueue.main.asyncAfter(deadline: .now() + 15, execute: timeout)
    }

    private func handleDisplayTargetStatus(_ status: TxdrDisplayTargetStatus) {
        let viewportChanged = activeDisplayTarget?.selection != status.selection
        if viewportChanged { metalTouchView.setInputCaptureEnabled(false) }
        activeDisplayTarget = status
        displayPickerState?.active = status
        view.setNeedsLayout()
        view.layoutIfNeeded()
        let wasWaitingForDisplaySnapshot = waitingForDisplaySnapshot
        waitingForDisplaySnapshot = false
        if viewportChanged || wasWaitingForDisplaySnapshot { updateInputForwarding() }
        guard status.requestID != 0, status.requestID == pendingDisplayRequest else { return }
        displayRequestTimeout?.cancel()
        pendingDisplayRequest = nil
        displayPickerState?.pending = false
        updateInputForwarding()
        if status.result == .active {
            displayPickerController?.dismiss(animated: true)
        } else {
            displayPickerState?.error = status.result
        }
    }

    private func showConnectionPreferences() {
        let requestPairing: ((@escaping (WirelessPairingDetails?) -> Void) -> Void)? = telemetry.connected && activeTransport == 1
            ? { [server] completion in server.requestUsbPairing(completion) } : nil
        let form = XDRConnectionView(chinese: isChinese, fpsLimit: min(120, UIScreen.main.maximumFramesPerSecond),
                                     preferences: connectionPreferences, requestPairing: requestPairing, apply: { [weak self] next in
            guard let self, next.save() else { return false }
            let previous = self.connectionPreferences
            self.connectionPreferences = next
            if self.manuallyDisconnected {
                self.reconnectDisplay()
            } else if previous.webRTC != next.webRTC || previous.wireless != next.wireless || previous.destination != next.destination ||
                      previous.signalingURL != next.signalingURL || previous.stunURL != next.stunURL ||
                      previous.turnURL != next.turnURL || previous.turnUsername != next.turnUsername ||
                      previous.turnPassword != next.turnPassword || previous.forceTurn != next.forceTurn || previous.key != next.key {
                self.endStream()
                self.startSelectedConnection(rebindWired: true)
            } else if next.webRTC && self.webRTCQuality(previous) != self.webRTCQuality(next) {
                self.endStream()
                self.startSelectedConnection()
            } else if next.wireless && !next.webRTC && previous.profile != next.profile {
                self.server.updateWirelessProfile(next.profile)
            } else if !self.telemetry.connected {
                self.startSelectedConnection(rebindWired: true)
            }
            self.refreshLocalizedTexts()
            self.dismiss(animated: true)
            return true
        }, cancel: { [weak self] in self?.dismiss(animated: true) })
        let sheet = UIHostingController(rootView: form)
        sheet.modalPresentationStyle = .formSheet
        sheet.preferredContentSize = CGSize(width: 580, height: 720)
        present(sheet, animated: true)
    }

    private func webRTCQuality(_ preferences: ConnectionPreferences) -> TxdrWebRTCQuality {
        let native = preferences.webRTCQualityWidth == -1 && preferences.webRTCQualityHeight == -1
        return TxdrWebRTCQuality(width: native ? .max : UInt16(clamping: preferences.webRTCQualityWidth),
                                 height: native ? .max : UInt16(clamping: preferences.webRTCQualityHeight),
                                 fps: UInt16(clamping: preferences.webRTCQualityFps),
                                 colorQuality: UInt16(clamping: preferences.webRTCColorQuality),
                                 targetBitrateMbps: preferences.webRTCCustomBitrate
                                    ? UInt16(clamping: preferences.webRTCBitrateMbps) : 0)
    }

    private func startSelectedConnection(rebindWired: Bool = false, recoveringExtendedDisplay: Bool = false) {
        metalTouchView.lowLatencyPencil = connectionPreferences.webRTC
        if connectionPreferences.webRTC {
            server.stop()
            webRTC.connect(pairingKey: connectionPreferences.key, settings: .init(
                signalingBaseURL: connectionPreferences.signalingURL,
                stunURL: connectionPreferences.stunURL,
                turnURL: connectionPreferences.turnURL,
                turnUsername: connectionPreferences.turnUsername,
                turnPassword: connectionPreferences.turnPassword,
                forceTurn: connectionPreferences.forceTurn,
                quality: webRTCQuality(connectionPreferences)))
        } else if !connectionPreferences.wireless {
            webRTC.disconnect()
            server.startListening(settings: wiredPortSettings, rebind: rebindWired,
                                  recoveringExtendedDisplay: recoveringExtendedDisplay)
        } else if let destination = connectionPreferences.destination {
            webRTC.disconnect()
            server.startWireless(destination, profile: connectionPreferences.profile,
                                 recoveringExtendedDisplay: recoveringExtendedDisplay)
        } else {
            webRTC.disconnect()
            server.stop()
            telemetry.statusText = isChinese ? "请在 XDR → 连接与画质中填写配对信息。" : "Enter pairing details in Connection and Quality."
        }
    }

    private func sendKeyframeRequest() { connectionPreferences.webRTC ? webRTC.sendKeyframeRequest() : server.sendKeyframeRequest() }
    private func sendInputReset() {
        keys = PeripheralKeys()
        lastCursorPresentation = nil
        lastMouseModeSent = nil
        connectionPreferences.webRTC ? webRTC.sendInputReset() : server.sendInputReset()
    }
    private func requestDisplayTargets() { connectionPreferences.webRTC ? webRTC.requestDisplayTargets() : server.requestDisplayTargets() }
    private func sendKeyboardState(_ usages: [UInt8]) {
        keys.overlay = usages
        transmitKeys()
    }

    private func transmitKeys() {
        let snapshot = keys.combined
        if connectionPreferences.webRTC { webRTC.sendKeyboardState(snapshot) }
        else { server.sendKeyboardState(snapshot) }
    }

    private var canForwardPeripherals: Bool {
        peripheralsEnabled && virtualKeyboardSceneActive && telemetry.connected && inputCaptureEnabled &&
        !manuallyDisconnected && !hostInputPaused && !awaitingDisconnect && deviceKeyboard.isHidden &&
        !editingHudPosition && !editingKeyboardPosition && !editingGameControls && !editingMouseButtons &&
        pendingDisplayRequest == nil && !waitingForDisplaySnapshot && presentedViewController == nil &&
        viewIfLoaded?.window?.isKeyWindow == true
    }

    private var ownsPointer: Bool {
        lockPointer && viewIfLoaded?.window?.windowScene?.pointerLockState?.isLocked == true
    }

    // Use UIKit's ordered physical key transitions directly. Never add a second
    // GCKeyboard stream: it can deliver a delayed duplicate of the same tap.
    override var canBecomeFirstResponder: Bool { true }

    private func releasePhysicalKeys() {
        guard !keys.hardware.isEmpty else { return }
        keys.releaseHardware()
        transmitKeys()
    }

    private func processPhysicalKeys(_ presses: Set<UIPress>, down: Bool) -> Set<UIPress> {
        guard canForwardPeripherals, hostSupportsVirtualKeyboard else {
            releasePhysicalKeys()
            return presses
        }
        var unhandled = presses
        for press in presses.sorted(by: { $0.timestamp < $1.timestamp }) {
            guard let code = press.key?.keyCode, let usage = UInt8(exactly: code.rawValue),
                  PeripheralKeys.accepts(usage) else { continue }
            unhandled.remove(press)
            guard keys.update(usage, down: down) else { continue }
            transmitKeys()
            if down { wakeFromOledBlack() }
        }
        return unhandled
    }

    override func pressesBegan(_ presses: Set<UIPress>, with event: UIPressesEvent?) {
        let rest = processPhysicalKeys(presses, down: true)
        if !rest.isEmpty { super.pressesBegan(rest, with: event) }
    }

    override func pressesEnded(_ presses: Set<UIPress>, with event: UIPressesEvent?) {
        let rest = processPhysicalKeys(presses, down: false)
        if !rest.isEmpty { super.pressesEnded(rest, with: event) }
    }

    override func pressesCancelled(_ presses: Set<UIPress>, with event: UIPressesEvent?) {
        let rest = processPhysicalKeys(presses, down: false)
        if !rest.isEmpty { super.pressesCancelled(rest, with: event) }
    }

    private func setupPeripherals() {
        peripherals.installScrollGestures(on: metalTouchView)
        peripherals.sensitivity = pointerPreferences.sensitivity
        peripherals.canForward = { [weak self] in self?.canForwardPeripherals == true }
        peripherals.pointerLocked = { [weak self] in self?.ownsPointer == true }
        metalTouchView.useSystemPointer = { [weak self] in
            guard let self else { return false }
            return self.canForwardPeripherals && !self.ownsPointer
        }
        peripherals.onMove = { [weak self] movement in
            guard let self else { return }
            // Pointer lock can be granted asynchronously. Apply the policy
            // before the very first relative move instead of waiting for HUD refresh.
            if self.lastMouseModeSent != true && self.supportsMouseMode { self.setHostMouseMode(true) }
            if self.supportsCursorPresentation && self.lastCursorPresentation != .windows {
                self.sendCursorPresentation(.windows)
            }
            self.metalTouchView.onMouseRelative?(movement)
        }
        peripherals.onButtons = { [weak self] mask in self?.metalTouchView.setPeripheralButtons(mask) }
        peripherals.onWheel = { [weak self] movement in
            guard let self else { return }
            let delta = self.pointerPreferences.wheelDelta(movement)
            self.wakeFromOledBlack()
            if self.connectionPreferences.webRTC { self.webRTC.sendMouseWheel(delta) }
            else { self.server.sendMouseWheel(delta) }
        }
        for name in [Notification.Name.GCKeyboardDidConnect, .GCKeyboardDidDisconnect,
                     .GCMouseDidConnect, .GCMouseDidDisconnect, UIWindow.didBecomeKeyNotification,
                     UIWindow.didResignKeyNotification] {
            NotificationCenter.default.addObserver(self, selector: #selector(peripheralDevicesChanged(_:)),
                                                   name: name, object: nil)
        }
        refreshPeripherals()
    }

    @objc private func peripheralDevicesChanged(_ notification: Notification) {
        let detached = notification.name == .GCKeyboardDidDisconnect
        DispatchQueue.main.async { [weak self] in
            if detached { self?.releasePhysicalKeys() }
            self?.refreshPeripherals()
        }
    }

    private func refreshPeripherals(suspend: Bool = false) {
        let enabled = !suspend && canForwardPeripherals
        if enabled && hostSupportsVirtualKeyboard {
            if !isFirstResponder { becomeFirstResponder() }
        } else {
            releasePhysicalKeys()
            if isFirstResponder { resignFirstResponder() }
        }
        let mouse = enabled && metalTouchView.mouseInputEnabled && hostSupportsMouseRelative && hostSupportsMouseButtonOnly
        peripherals.refresh(mouseEnabled: mouse)
        let attached = mouse && peripherals.hasMouse
        let requested = attached && !pointerPreferences.useIPadPointer
        if requested != lockPointer {
            lockPointer = requested
            setNeedsUpdateOfPrefersPointerLocked()
        }
        let presentation = pointerPreferences.presentation(active: attached, locked: ownsPointer)
        if supportsMouseMode && metalTouchView.mouseInputEnabled && virtualKeyboardSceneActive && !awaitingDisconnect {
            setHostMouseMode(metalTouchView.mouseTrackpadEnabled || presentation == .windows)
        }
        if supportsCursorPresentation && telemetry.connected && lastCursorPresentation != presentation {
            sendCursorPresentation(presentation)
        }
        if !enabled { metalTouchView.setPeripheralButtons(0) }
    }

    private func sendCursorPresentation(_ presentation: CursorPresentation) {
        if connectionPreferences.webRTC { webRTC.sendCursorPresentation(presentation.rawValue) }
        else { server.sendCursorPresentation(presentation.rawValue) }
        lastCursorPresentation = presentation
    }

    override func present(_ viewControllerToPresent: UIViewController, animated flag: Bool,
                          completion: (() -> Void)? = nil) {
        refreshPeripherals(suspend: true)
        super.present(viewControllerToPresent, animated: flag, completion: completion)
    }
    private func sendPenEvent(_ event: TxdrPenEvent) { connectionPreferences.webRTC ? webRTC.sendPenEvent(event) : server.sendPenEvent(event) }
    private func sendTouchBatch(_ points: [TxdrTouchPoint], palmRejected: Bool) {
        if connectionPreferences.webRTC { webRTC.sendTouchBatch(points, palmRejected: palmRejected) }
        else { server.sendTouchBatch(points, palmRejected: palmRejected) }
    }
    private func sendClientStats(_ stats: TxdrClientStats) { connectionPreferences.webRTC ? webRTC.sendClientStats(stats) : server.sendClientStats(stats) }
    private func sendText(_ value: String, completion: @escaping (Bool) -> Void) {
        if connectionPreferences.webRTC { webRTC.sendText(value, completion: completion) }
        else { server.sendText(value, completion: completion) }
    }

    private func showAppInformation() {
        let bundle = Bundle.main
        let version = bundle.object(forInfoDictionaryKey: "TetherXDRReleaseVersion") as? String
            ?? bundle.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String ?? "—"
        let build = bundle.object(forInfoDictionaryKey: "CFBundleVersion") as? String ?? "—"
        let osVersion = UIDevice.current.systemVersion
        let protocolVersion = TxdrProtocol.version
        let message = isChinese
            ? "TetherXDR · Windows 扩展显示\n版本 \(version) · 构建 \(build)\niPadOS \(osVersion) · TXDR 协议 v\(protocolVersion)\nUSB-C、有线网卡、无线直连或跨网中继"
            : "TetherXDR · Windows display extension\nVersion \(version) · Build \(build)\niPadOS \(osVersion) · TXDR protocol v\(protocolVersion)\nUSB-C, wired Ethernet, wireless direct or internet relay"
        let alert = UIAlertController(title: isChinese ? "软件信息" : "About TetherXDR",
                                      message: message, preferredStyle: .alert)
        alert.addAction(UIAlertAction(title: isChinese ? "完成" : "Done", style: .cancel))
        present(alert, animated: true)
    }

    private func connectionAction() -> XDRMenuController.Item {
        if manuallyDisconnected {
            let title = awaitingDisconnect
                ? (isChinese ? "正在断开连接…" : "Disconnecting…")
                : (isChinese ? "重新连接" : "Reconnect")
            return .init(title: title, icon: "link", enabled: !awaitingDisconnect) { [weak self] in
                self?.reconnectDisplay()
            }
        }
        if !telemetry.connected {
            return .init(title: isChinese ? "重新连接到 XDR 扩展屏" : "Reconnect to XDR Extended Display",
                         icon: "link", enabled: !awaitingDisconnect) { [weak self] in
                self?.recoverExtendedDisplay()
            }
        }
        return .init(title: isChinese ? "手动断开连接" : "Disconnect",
                     icon: "link", destructive: true) { [weak self] in
            self?.disconnectDisplay()
        }
    }

    private func disconnectDisplay() {
        guard !manuallyDisconnected else { return }
        manuallyDisconnected = true
        awaitingDisconnect = true
        disconnectMessage = nil
        UserDefaults.standard.set(true, forKey: "TetherXDR.manuallyDisconnected")
        endStream()
        refreshLocalizedTexts()
        let finish: (String?) -> Void = { [weak self] failure in
            DispatchQueue.main.async {
                guard let self else { return }
                self.awaitingDisconnect = false
                self.endStream()
                self.disconnectMessage = failure
                self.finishBackgroundTransition(generation: self.backgroundGeneration)
                self.refreshLocalizedTexts()
            }
        }
        if connectionPreferences.webRTC {
            webRTC.disconnectDisplay { removed in
                finish(removed ? nil : (self.isChinese
                    ? "本机已断开，尚未收到 Windows 的撤屏确认。"
                    : "Disconnected locally. Windows display removal is unconfirmed."))
            }
        } else {
            server.disconnectDisplay { result in
                switch result {
                case .removed: finish(nil)
                case .removalFailed:
                    finish(self.isChinese ? "Windows 撤除扩展屏失败，可重新连接后重试。" : "Windows could not remove the display. Reconnect to retry.")
                case .unconfirmed:
                    finish(self.isChinese ? "本机已断开，尚未收到 Windows 的撤屏确认。" : "Disconnected locally. Windows display removal is unconfirmed.")
                }
            }
        }
    }

    private func reconnectDisplay() {
        guard manuallyDisconnected, !awaitingDisconnect else { return }
        manuallyDisconnected = false
        disconnectMessage = nil
        UserDefaults.standard.set(false, forKey: "TetherXDR.manuallyDisconnected")
        telemetry.statusText = isChinese ? "正在等待 Windows" : "Waiting for Windows"
        refreshLocalizedTexts()
        startSelectedConnection()
    }

    private func recoverExtendedDisplay() {
        guard !awaitingDisconnect else { return }
        displayPickerController?.dismiss(animated: true)
        manuallyDisconnected = false
        UserDefaults.standard.set(false, forKey: "TetherXDR.manuallyDisconnected")
        disconnectMessage = nil
        waitingForDisplaySnapshot = false
        displayRequestTimeout?.cancel()
        pendingDisplayRequest = nil
        displayPickerState?.pending = false
        endStream()
        telemetry.statusText = isChinese ? "正在重新连接到 XDR 扩展屏…" : "Reconnecting to XDR Extended Display…"
        displayPickerState?.connectionStatus = localizedConnectionStatus
        refreshLocalizedTexts()
        startSelectedConnection(rebindWired: true, recoveringExtendedDisplay: true)
    }

    private func endStream() {
        webRTCDisplayCadence.negotiated = nil
        telemetry.connected = false
        updateDisplayLinks()
        statsLock.lock()
        mediaEpoch &+= 1
        lastDecodedID = nil
        missingFrames = 0
        pendingVideoStats = false
        pendingOutputStats = false
        presentedFramesInWindow = 0
        webRTCFramesInWindow = 0
        webRTCPresentationUsInWindow = 0
        webRTCPresentationSamplesInWindow = 0
        decodedFramesInWindow = 0
        submittedFramesInWindow = 0
        queueWaitUsInWindow = 0
        vsyncCallbacksInWindow = 0
        lastHudSampleTime = CACurrentMediaTime()
        lastVideoFrameTime = lastHudSampleTime
        telemetry.fps = 0
        telemetry.decodedFps = 0
        telemetry.submittedFps = 0
        telemetry.vsyncHz = 0
        statsLock.unlock()
        telemetry.tcpRoundTripMs = nil
        telemetry.tcpRetransmitPercent = nil
        telemetry.adaptationState = nil
        telemetry.adaptiveSendFPS = nil
        hostSupportsVirtualKeyboard = false
        hostSupportsDisplayTargets = false
        hostSupportsInputText = false
        hostSupportsMouseInput = false
        hostSupportsMouseButtonOnly = false
        hostSupportsMouseSideButtons = false
        hostSupportsMouseRelative = false
        hostSupportsMouseRecenter = false
        mouseRecenterTimeout?.cancel()
        mouseRecenterTimeout = nil
        mouseRecenterTimeout?.cancel()
        mouseRecenterTimeout = nil
        hostSupportsMouseMode = false
        supportsCursorPresentation = false
        keys = PeripheralKeys()
        lastCursorPresentation = nil
        lastMouseModeSent = nil
        keyboardHostLocked = false
        desktopCapturePaused = false
        closeDeviceKeyboard()
        activeDisplayTarget = nil
        waitingForDisplaySnapshot = false
        pendingDisplayRequest = nil
        displayRequestTimeout?.cancel()
        displayPickerState?.pending = false
        displayPickerState?.isConnected = false
        displayPickerState?.supportsDisplayTargets = false
        displayPickerState?.targets = nil
        displayPickerState?.active = nil
        displayPickerState?.error = nil
        displayPickerState?.timedOut = false
        displayPickerState?.connectionStatus = localizedConnectionStatus
        wirelessContentSize = nil
        view.setNeedsLayout()
        idleCard.isHidden = false
        updateInputForwarding()
        // Keep VideoToolbox teardown ordered with packet decoding.
        decodeQueue.async { [weak self] in
            self?.decoder.reset()
            self?.renderer?.reset()
        }
        audioPlayer.stop()
        isOledBlackActive = false
        hostRequestedOledBlack = false
        renderer?.setOledBlack(false)
    }

    private func setupBindings() {
        metalTouchView.shouldForwardMouseAt = { [weak self] point in
            guard let self else { return false }
            let rootPoint = self.metalTouchView.convert(point, to: self.view)
            guard let hit = self.view.hitTest(rootPoint, with: nil) else { return false }
            return hit === self.metalTouchView || hit.isDescendant(of: self.metalTouchView)
        }
        metalTouchView.onPenEvent = { [weak self] ev in
            self?.wakeFromOledBlack()
            self?.sendPenEvent(ev)
        }

        metalTouchView.onTouchBatch = { [weak self] pts, palm in
            self?.wakeFromOledBlack()
            self?.sendTouchBatch(pts, palmRejected: palm)
        }

        metalTouchView.onMouseEvent = { [weak self] event in
            guard let self, self.hostSupportsMouseInput else { return }
            if !event.x.isFinite || !event.y.isFinite { guard self.hostSupportsMouseButtonOnly else { return } }
            self.wakeFromOledBlack()
            var compatibleEvent = event
            if !self.hostSupportsMouseSideButtons { compatibleEvent.buttons &= 0x07 }
            if self.connectionPreferences.webRTC { self.webRTC.sendMouseEvent(compatibleEvent) }
            else { self.server.sendMouseEvent(compatibleEvent) }
        }
        metalTouchView.onMouseRelative = { [weak self] movement in
            guard let self, self.hostSupportsMouseRelative else { return }
            self.wakeFromOledBlack()
            if self.connectionPreferences.webRTC { self.webRTC.sendMouseRelative(movement) }
            else { self.server.sendMouseRelative(movement) }
        }

        renderer?.onFramePresented = { [weak self] renderUs, outputFlags, outputWidth, outputHeight in
            guard let self else { return }
            self.statsLock.lock()
            self.presentedFramesInWindow += 1
            self.lastRenderUs = renderUs
            self.mediaSnapshot.presentedOutputFlags = outputFlags
            self.mediaSnapshot.presentedWidth = outputWidth
            self.mediaSnapshot.presentedHeight = outputHeight
            self.pendingOutputStats = true
            self.statsLock.unlock()
        }

        renderer?.onFrameSubmitted = { [weak self] queueWaitUs in
            guard let self else { return }
            self.statsLock.lock()
            self.submittedFramesInWindow += 1
            self.queueWaitUsInWindow += UInt64(queueWaitUs)
            self.statsLock.unlock()
        }

        let connectionStatus: (Bool, String, Bool) -> Void = { [weak self] connected, msg, fromRTC in
            DispatchQueue.main.async {
                guard let self, !self.manuallyDisconnected, self.connectionPreferences.webRTC == fromRTC else { return }
                let wasConnected = self.telemetry.connected
                if !connected { self.startupDisplayPending = false }
                if connected && !wasConnected {
                    self.startupDisplayPending = true
                    if self.hostSupportsDisplayTargets { self.requestDisplayTargets() }
                }
                self.telemetry.connected = connected
                self.updateDisplayLinks()
                self.telemetry.statusText = msg
                self.displayPickerState?.isConnected = connected
                self.displayPickerState?.connectionStatus = self.localizedConnectionStatus
                self.idleCard.isHidden = connected && !self.desktopCapturePaused
                if !connected {
                    self.endStream()
                } else {
                    self.updateInputForwarding()
                }
                self.refreshLocalizedTexts()
            }
        }

        server.onConnectionStateChanged = { connected, message in connectionStatus(connected, message, false) }
        webRTC.onStatus = { connected, message in connectionStatus(connected, message, true) }

        server.onSetupFailure = { [weak self] stage, code in
            DispatchQueue.main.async {
                guard let self, !self.manuallyDisconnected else { return }
                let names = self.isChinese ? ["Windows", "虚拟显示驱动", "桌面捕获", "视频编码"] :
                                             ["Windows", "virtual display driver", "desktop capture", "video encoder"]
                let name = names.indices.contains(Int(stage)) ? names[Int(stage)] : "Windows"
                let detail = code == 0 ? "" : " · Code \(code)"
                self.telemetry.connected = false
                self.updateDisplayLinks()
                self.telemetry.statusText = self.isChinese ? "已连上 Windows · 等待\(name)\(detail)" : "Windows connected · waiting for \(name)\(detail)"
                self.displayPickerState?.isConnected = false
                self.displayPickerState?.connectionStatus = self.localizedConnectionStatus
                self.idleCard.isHidden = false
                self.updateInputForwarding()
                self.refreshLocalizedTexts()
            }
        }

        let handleHelloAck: (TxdrHelloAck, Bool) -> Void = { [weak self] ack, fromRTC in
            DispatchQueue.main.async {
                guard let self, !self.manuallyDisconnected, self.connectionPreferences.webRTC == fromRTC else { return }
                self.telemetry.width = ack.streamWidth
                self.telemetry.height = ack.streamHeight
                self.telemetry.refreshHz = ack.refreshHz
                if self.connectionPreferences.webRTC {
                    self.webRTCDisplayCadence.negotiated = ack.refreshHz
                    self.updateDisplayLinks()
                }
                self.telemetry.fps = 0
                self.telemetry.hostOutputFps = 0
                self.telemetry.hasLinkDiagnostics = false
                self.telemetry.decodedWidth = 0
                self.telemetry.decodedHeight = 0
                self.telemetry.decodedFormat = ""
                self.statsLock.lock()
                self.telemetry.presentedWidth = 0
                self.telemetry.presentedHeight = 0
                self.telemetry.presentedOutputFlags = 0
                self.statsLock.unlock()
                self.telemetry.negotiatedRateKnown = false
                self.telemetry.negotiatedRateState = 0
                self.telemetry.chromaMode = ack.chromaMode
                self.telemetry.colorSpace = ack.colorSpace
                self.telemetry.transportLabel = self.transportLabel(ack.transportActive)
                self.activeTransport = ack.transportActive
                self.hostSupportsVirtualKeyboard = ack.supportsVirtualKeyboard
                self.hostSupportsDisplayTargets = ack.supportsDisplayTargets
                if ack.supportsDisplayTargets && self.startupDisplayPending {
                    self.requestDisplayTargets()
                }
                self.displayPickerState?.isConnected = self.telemetry.connected
                self.displayPickerState?.supportsDisplayTargets = ack.supportsDisplayTargets
                self.displayPickerState?.connectionStatus = self.localizedConnectionStatus
                self.hostSupportsInputText = ack.supportsInputText
                self.hostSupportsMouseInput = ack.supportsMouseInput
                self.hostSupportsMouseButtonOnly = ack.supportsMouseButtonOnly
                self.hostSupportsMouseSideButtons = ack.supportsMouseSideButtons
                self.hostSupportsMouseRelative = ack.supportsMouseRelative
                self.hostSupportsMouseRecenter = ack.supportsMouseRecenter
                self.hostSupportsMouseMode = ack.supportsMouseMode
                self.supportsCursorPresentation = ack.supportsCursorPresentation
                self.lastCursorPresentation = nil
                self.lastMouseModeSent = nil
                self.updateInputForwarding()
                if ack.transportActive >= 3 && ack.streamWidth > 0 && ack.streamHeight > 0 {
                    self.wirelessContentSize = CGSize(width: CGFloat(ack.streamWidth), height: CGFloat(ack.streamHeight))
                } else {
                    self.wirelessContentSize = nil
                }
                self.view.setNeedsLayout()
                let limit = Float(min(120, UIScreen.main.maximumFramesPerSecond))
                let maxFps = ack.transportActive >= 3 ? min(limit, Float(ack.refreshHz)) : limit
                if !self.connectionPreferences.webRTC {
                    self.displayLink?.preferredFrameRateRange = CAFrameRateRange(minimum: maxFps, maximum: maxFps, preferred: maxFps)
                }
                self.telemetry.targetBitrateMbps = Double(ack.targetBitrateKbps) / 1000.0
                if ack.supportsDisplayTargets { self.refreshDisplayTargets() }
            }
        }

        server.onHelloAck = { handleHelloAck($0, false) }
        webRTC.onHelloAck = { handleHelloAck($0, true) }
        server.onDisplayTargets = { [weak self] targets in
            DispatchQueue.main.async {
                guard let self, self.telemetry.connected, self.hostSupportsDisplayTargets else { return }
                self.displayPickerState?.targets = targets
                if let state = self.displayPickerState {
                    let host = DisplayDefaults.hostKey(pairingKey: self.displayPairingKey, targets: targets)
                    state.currentHost = host
                    state.canSaveDefault = host != nil && self.telemetry.connected && self.hostSupportsDisplayTargets
                    state.defaultID = host.flatMap { DisplayDefaults.load($0) }
                }
                if self.startupDisplayPending {
                    self.startupDisplayPending = false
                    guard self.pendingDisplayRequest == nil,
                          let host = DisplayDefaults.hostKey(pairingKey: self.displayPairingKey, targets: targets),
                          let id = DisplayDefaults.load(host) else { return }
                    if id.isEmpty {
                        if self.activeDisplayTarget?.id.isEmpty == false {
                            self.selectDisplayTarget(TxdrDisplaySelection())
                        }
                    } else if let selection = DisplayDefaults.resolve(id, targets: targets),
                              self.activeDisplayTarget?.id != selection.id {
                        self.selectDisplayTarget(selection)
                    }
                }
            }
        }

        server.onDisplayTargetStatus = { [weak self] status in
            DispatchQueue.main.async {
                guard let self, self.telemetry.connected else { return }
                self.handleDisplayTargetStatus(status)
            }
        }

        server.onVideoSourceChanged = { [weak self] in
            self?.decodeQueue.async { [weak self] in
                self?.decoder.reset()
                self?.renderer?.reset()
            }
        }

        server.onLinkDiagnostics = { [weak self] diagnostic in
            DispatchQueue.main.async {
                guard let self, self.telemetry.connected, !self.manuallyDisconnected else { return }
                self.telemetry.transportLabel = self.transportLabel(diagnostic.transportActive) +
                    (self.connectionPreferences.webRTC ? "" : " / TXDR TCP")
                self.telemetry.width = diagnostic.streamWidth
                self.telemetry.height = diagnostic.streamHeight
                self.telemetry.refreshHz = diagnostic.refreshHz
                self.telemetry.colorSpace = diagnostic.colorSpace
                self.telemetry.chromaMode = diagnostic.chromaMode
                self.telemetry.targetBitrateMbps = Double(diagnostic.targetBitrateKbps) / 1000.0
                self.telemetry.adaptationState = diagnostic.adaptationState
                self.telemetry.adaptiveSendFPS = diagnostic.adaptiveSendFPS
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
                self.telemetry.tcpRoundTripMs = diagnostic.roundTripUs.map { Double($0) / 1_000 }
                self.telemetry.tcpRetransmitPercent = diagnostic.retransmitPpm.map { Double($0) / 10_000 }
            }
        }

        server.onVideoPacket = { [weak self] meta, payload, transferUs, completion in
            guard let self else {
                completion()
                return
            }
            self.statsLock.lock()
            let epoch = self.mediaEpoch
            self.statsLock.unlock()
            self.decodeQueue.async {
                self.decoder.processVideoPacket(meta: meta, payload: payload, completion: completion) { baseBuf, chromaBuf, frameMeta, decodeUs in
                    self.statsLock.lock()
                    guard self.mediaEpoch == epoch else { self.statsLock.unlock(); return }
                    if let previous = self.lastDecodedID {
                        let distance = frameMeta.frameId &- previous
                        if distance > 1 && distance < 10000 { self.missingFrames &+= distance - 1 }
                    }
                    self.lastDecodedID = frameMeta.frameId
                    self.decodedFramesInWindow += 1
                    self.statsLock.unlock()
                    self.noteRemoteVideoFrame()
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
                    guard self.mediaEpoch == epoch else { self.statsLock.unlock(); return }
                    self.pendingVideoStats = true
                    self.mediaSnapshot.captureMs = Double(frameMeta.captureUs) / 1000.0
                    self.mediaSnapshot.convertMs = Double(frameMeta.convertUs) / 1000.0
                    self.mediaSnapshot.encodeMs = Double(frameMeta.encodeUs) / 1000.0
                    self.mediaSnapshot.transferMs = Double(transferUs) / 1000.0
                    self.mediaSnapshot.decodeMs = Double(decodeUs) / 1000.0
                    self.mediaSnapshot.bitrateMbps = Double(frameMeta.bitrateKbps) / 1000.0
                    self.mediaSnapshot.isHardwareDecode = self.decoder.isHardwareAccelerated
                    self.mediaSnapshot.colorSpace = frameMeta.colorSpace
                    self.mediaSnapshot.chromaMode = frameMeta.chromaMode
                    self.mediaSnapshot.codec = frameMeta.codec
                    self.mediaSnapshot.decodedWidth = UInt16(clamping: CVPixelBufferGetWidth(baseBuf))
                    self.mediaSnapshot.decodedHeight = UInt16(clamping: CVPixelBufferGetHeight(baseBuf))
                    self.mediaSnapshot.renderedChroma444 = chromaBuf != nil
                    self.statsLock.unlock()
                }
            }
        }

        server.onAudioStopped = { [weak self] in self?.audioPlayer.stop() }
        server.onAudioPacket = { [weak self] _, pcm in
            self?.audioPlayer.enqueuePCM(pcm)
        }

        server.onDisplayState = { [weak self] state in
            DispatchQueue.main.async {
                guard let self else { return }
                if state == .pcLockedOrSleep || state == .active {
                    self.keyboardHostLocked = state == .pcLockedOrSleep
                    if self.keyboardHostLocked { self.closeDeviceKeyboard() }
                    self.updateInputForwarding()
                }
                if state == .pcLockedOrSleep || state == .idleOledBlack {
                    if self.oledProtectEnabled {
                        self.hostRequestedOledBlack = true
                        self.isOledBlackActive = true
                        self.renderer?.setOledBlack(true)
                        self.updateWebRTCVideoVisibility()
                    }
                } else if state == .active {
                    self.hostRequestedOledBlack = false
                    self.wakeFromOledBlack()
                }
            }
        }

        server.onDesktopCaptureState = { [weak self] state in
            DispatchQueue.main.async { self?.updateDesktopCaptureState(state) }
        }

        server.onMouseRecenterStatus = { [weak self] status in
            DispatchQueue.main.async { [weak self] in
                guard let self, !self.connectionPreferences.webRTC, self.mouseRecenterTimeout != nil else { return }
                self.showMouseRecenterResult(status)
            }
        }
        webRTC.onMouseRecenterStatus = { [weak self] status in
            DispatchQueue.main.async { [weak self] in
                guard let self, self.connectionPreferences.webRTC, self.mouseRecenterTimeout != nil else { return }
                self.showMouseRecenterResult(status)
            }
        }
        webRTC.onSetupFailure = { [weak self] stage, code in self?.server.onSetupFailure?(stage, code) }
        webRTC.onDisplayTargets = { [weak self] targets in self?.server.onDisplayTargets?(targets) }
        webRTC.onDisplayTargetStatus = { [weak self] status in self?.server.onDisplayTargetStatus?(status) }
        webRTC.onDisplayState = { [weak self] state in self?.server.onDisplayState?(state) }
        webRTC.onDesktopCaptureState = { [weak self] state in self?.server.onDesktopCaptureState?(state) }
        webRTC.onLinkDiagnostics = { [weak self] diagnostic in self?.server.onLinkDiagnostics?(diagnostic) }
        webRTC.onVideoTrack = { [weak self] track in
            DispatchQueue.main.async {
                guard let self else { return }
                if let renderer = self.webRTCVideoRenderer {
                    self.webRTCVideoTrack?.remove(renderer)
                }
                self.statsLock.lock()
                self.webRTCPresentationGeneration &+= 1
                let presentationGeneration = self.webRTCPresentationGeneration
                self.webRTCReceivedFrameSequence = 0
                self.webRTCObservedPresentation = false
                self.telemetry.webRTCPresentationMeasured = false
                self.statsLock.unlock()
                self.webRTCDrawableProxy?.deactivate(generation: presentationGeneration)
                self.webRTCVideoTrack = track
                guard let track else {
                    self.webRTCVideoRenderer = nil
                    self.updateWebRTCVideoVisibility()
                    return
                }
                self.installWebRTCMetalViewObserver()
                let renderer = CountingRTCVideoRenderer(target: self.webRTCVideoView) { [weak self] in
                    guard let self else { return }
                    let receivedAt = CACurrentMediaTime()
                    self.statsLock.lock()
                    guard self.webRTCPresentationGeneration == presentationGeneration else {
                        self.statsLock.unlock()
                        return
                    }
                    self.webRTCFramesInWindow += 1
                    self.webRTCReceivedFrameSequence &+= 1
                    let receivedSequence = self.webRTCReceivedFrameSequence
                    self.lastVideoFrameTime = receivedAt
                    self.statsLock.unlock()
                    if receivedSequence == 1 {
                        DispatchQueue.main.async { [weak self] in
                            guard let self, self.webRTCPresentationGeneration == presentationGeneration else { return }
                            self.updateDisplayLinks()
                        }
                    }
                    self.webRTCDrawableProxy?.didReceiveFrame(sequence: receivedSequence, receivedAt: receivedAt,
                                                              generation: presentationGeneration)
                    if self.isWebRTCLowLatencyEnabled {
                        self.requestWebRTCFrameDraw(generation: presentationGeneration)
                    }
                }
                self.webRTCVideoRenderer = renderer
                self.webRTCDrawableProxy?.activate(generation: presentationGeneration) { [weak self] token, micros in
                    guard let self else { return }
                    self.statsLock.lock()
                    if self.webRTCPresentationGeneration == token {
                        self.presentedFramesInWindow += 1
                        self.webRTCObservedPresentation = true
                        if let micros {
                            self.webRTCPresentationUsInWindow += UInt64(micros)
                            self.webRTCPresentationSamplesInWindow += 1
                        }
                    }
                    self.statsLock.unlock()
                }
                // Enable reception before add(): an already-running track can
                // deliver its first (and sometimes only static desktop) frame immediately.
                self.updateWebRTCVideoVisibility()
                track.add(renderer)
            }
        }
    }

    private func wakeFromOledBlack() {
        guard !hostRequestedOledBlack || !oledProtectEnabled else { return }
        statsLock.lock()
        lastVideoFrameTime = CACurrentMediaTime()
        statsLock.unlock()
        if isOledBlackActive {
            isOledBlackActive = false
            renderer?.setOledBlack(false)
            updateWebRTCVideoVisibility()
        }
    }

    private func noteRemoteVideoFrame() {
        statsLock.lock()
        lastVideoFrameTime = CACurrentMediaTime()
        statsLock.unlock()
    }

    private func updateWebRTCVideoVisibility() {
        let visible = connectionPreferences.webRTC && webRTCVideoTrack != nil && !isOledBlackActive
        webRTCVideoView.isHidden = !visible
        webRTCDrawableProxy?.setVisible(visible)
        updateDisplayLinks()
    }

    private func installWebRTCMetalViewObserver() {
        guard let metalView = webRTCVideoView.subviews.first(where: { $0 is MTKView }) as? MTKView else { return }
        if metalView === webRTCMetalView, let proxy = webRTCDrawableProxy, metalView.delegate === proxy { return }
        webRTCMetalView = metalView
        (metalView.layer as? CAMetalLayer)?.maximumDrawableCount = 3
        guard let forwarder = metalView.delegate else { return }
        let proxy = RTCMTLDrawablePresentationProxy()
        proxy.forwarder = forwarder
        metalView.delegate = proxy
        webRTCDrawableProxy = proxy
    }

    private func setWebRTCLowLatencyMode(_ enabled: Bool) {
        webRTCDrawRequestLock.lock()
        guard webRTCLowLatencyMode != enabled else {
            webRTCDrawRequestLock.unlock()
            return
        }
        webRTCLowLatencyMode = enabled
        webRTCDrawRequestLock.unlock()
        updateDisplayLinks()
        if enabled, webRTCVideoTrack != nil {
            requestWebRTCFrameDraw(generation: webRTCPresentationGeneration)
        }
    }

    private func requestWebRTCFrameDraw(generation: UInt64) {
        webRTCDrawRequestLock.lock()
        guard !webRTCDrawRequestPending else {
            webRTCDrawRequestLock.unlock()
            return
        }
        webRTCDrawRequestPending = true
        webRTCDrawRequestLock.unlock()
        DispatchQueue.main.async { [weak self] in
            guard let self else { return }
            self.webRTCDrawRequestLock.lock()
            self.webRTCDrawRequestPending = false
            self.webRTCDrawRequestLock.unlock()
            guard self.isWebRTCLowLatencyEnabled, !self.displayLinksSuspended,
                  self.webRTCPresentationGeneration == generation,
                  self.connectionPreferences.webRTC,
                  !self.webRTCVideoView.isHidden,
                  let metalView = self.webRTCMetalView else { return }
            // RTCMTLVideoView has already received the frame; its renderer keeps
            // only the newest buffer, so this coalesced request never queues frames.
            metalView.draw()
        }
    }

    private var isWebRTCLowLatencyEnabled: Bool {
        webRTCDrawRequestLock.lock()
        defer { webRTCDrawRequestLock.unlock() }
        return webRTCLowLatencyMode
    }

    private func startDisplayLink() {
        let link = CADisplayLink(target: self, selector: #selector(onVSync))
        // Request the native ProMotion cadence on the 11-inch iPad Pro (M4).
        link.preferredFrameRateRange = CAFrameRateRange(minimum: 120, maximum: 120, preferred: 120)
        link.add(to: .main, forMode: .common)
        displayLink = link

        #if !targetEnvironment(simulator)
        if renderer != nil {
            let wired = CAMetalDisplayLink(metalLayer: metalTouchView.metalLayer)
            wired.delegate = self
            wired.preferredFrameRateRange = link.preferredFrameRateRange
            wired.preferredFrameLatency = 2
            wired.isPaused = true
            wired.add(to: .main, forMode: .common)
            wiredDisplayLink = wired
        }
        #endif
        updateDisplayLinks()
    }

    private func updateDisplayLinks() {
        let usesWiredLink = wiredDisplayLink != nil && telemetry.connected &&
            !connectionPreferences.wireless && !connectionPreferences.webRTC
        wiredDisplayLink?.isPaused = displayLinksSuspended || !usesWiredLink
        if connectionPreferences.webRTC {
            let screen = viewIfLoaded?.window?.screen ?? UIScreen.main
            // Never drive WebRTC through the wired display link. The native
            // renderer owns its clock in both modes. Low latency adds an
            // immediate draw after frame delivery without disabling ingestion.
            displayLink?.isPaused = true
            if let metal = webRTCMetalView {
                webRTCDisplayCadence.apply(to: metal, requested: connectionPreferences.webRTCQualityFps,
                                           maximum: screen.maximumFramesPerSecond,
                                           hasTrack: webRTCVideoTrack != nil,
                                           visible: !webRTCVideoView.isHidden,
                                           suspended: displayLinksSuspended)
            }
        } else {
            displayLink?.isPaused = displayLinksSuspended || usesWiredLink || !telemetry.connected
            webRTCMetalView?.isPaused = true
        }
    }

    func metalDisplayLink(_ link: CAMetalDisplayLink, needsUpdate update: CAMetalDisplayLink.Update) {
        countDisplayTick()
        renderer?.renderOnVSync(screen: view.window?.screen ?? UIScreen.main, drawable: update.drawable)
    }

    private func countDisplayTick() {
        statsLock.lock()
        vsyncCallbacksInWindow += 1
        statsLock.unlock()
    }

    @objc private func onVSync() {
        countDisplayTick()
        guard !connectionPreferences.webRTC else { return }
        renderer?.renderOnVSync(screen: view.window?.screen ?? UIScreen.main)
    }

    private func startHudTimer() {
        hudTimer = Timer.scheduledTimer(withTimeInterval: 0.5, repeats: true) { [weak self] _ in
            guard let self else { return }
            // Repair missed scene callbacks (e.g. interruption during window
            // restoration). The host lock and capture gates remain authoritative.
            if let scene = self.viewIfLoaded?.window?.windowScene {
                let foreground = scene.activationState == .foregroundActive
                if self.virtualKeyboardSceneActive != foreground {
                    self.setVirtualKeyboardSceneActive(foreground)
                }
            }
            self.refreshPeripherals()
            let now = CACurrentMediaTime()
            self.statsLock.lock()
            let elapsed = now - self.lastHudSampleTime
            let isWebRTC = self.connectionPreferences.webRTC
            let dropped = self.missingFrames
            self.missingFrames = 0
            if !isWebRTC && self.pendingOutputStats {
                self.telemetry.presentedOutputFlags = self.mediaSnapshot.presentedOutputFlags
                self.telemetry.presentedWidth = self.mediaSnapshot.presentedWidth
                self.telemetry.presentedHeight = self.mediaSnapshot.presentedHeight
            }
            if !isWebRTC && self.pendingVideoStats {
                self.telemetry.captureMs = self.mediaSnapshot.captureMs
                self.telemetry.convertMs = self.mediaSnapshot.convertMs
                self.telemetry.encodeMs = self.mediaSnapshot.encodeMs
                self.telemetry.transferMs = self.mediaSnapshot.transferMs
                self.telemetry.decodeMs = self.mediaSnapshot.decodeMs
                self.telemetry.bitrateMbps = self.mediaSnapshot.bitrateMbps
                self.telemetry.isHardwareDecode = self.mediaSnapshot.isHardwareDecode
                self.telemetry.colorSpace = self.mediaSnapshot.colorSpace
                self.telemetry.chromaMode = self.mediaSnapshot.chromaMode
                self.telemetry.codec = self.mediaSnapshot.codec
                self.telemetry.decodedWidth = self.mediaSnapshot.decodedWidth
                self.telemetry.decodedHeight = self.mediaSnapshot.decodedHeight
                self.telemetry.renderedChroma444 = self.mediaSnapshot.renderedChroma444
            }
            self.pendingOutputStats = false
            self.pendingVideoStats = false
            let webRTCReceiveFps = Double(self.webRTCFramesInWindow) / max(elapsed, 0.001)
            let rates = MeasuredDisplayRates(
                vsyncCallbacks: self.vsyncCallbacksInWindow,
                decodedFrames: self.decodedFramesInWindow,
                submittedFrames: self.submittedFramesInWindow,
                presentedFrames: self.presentedFramesInWindow,
                elapsed: elapsed
            )
            self.telemetry.webRTCPresentationMeasured = self.webRTCObservedPresentation
            let fps = isWebRTC && !self.webRTCObservedPresentation ? webRTCReceiveFps : rates.contentFps
            let receivedFrame = self.lastVideoFrameTime >= self.lastHudSampleTime
            let idleDuration = now - self.lastVideoFrameTime
            self.presentedFramesInWindow = 0
            self.webRTCFramesInWindow = 0
            self.decodedFramesInWindow = 0
            let meanQueueWaitUs = self.submittedFramesInWindow > 0
                ? UInt32(clamping: self.queueWaitUsInWindow / UInt64(self.submittedFramesInWindow))
                : 0
            self.queueWaitUsInWindow = 0
            self.submittedFramesInWindow = 0
            self.vsyncCallbacksInWindow = 0
            self.lastHudSampleTime = now
            let renderUs = isWebRTC
                ? UInt32(clamping: self.webRTCPresentationUsInWindow / max(1, self.webRTCPresentationSamplesInWindow))
                : self.lastRenderUs
            self.webRTCPresentationUsInWindow = 0
            self.webRTCPresentationSamplesInWindow = 0
            let pixelFormat = self.lastPixelFormat
            let decodeUs = self.lastDecodeUs
            let transferUs = self.lastTransferUs
            self.telemetry.fps = fps
            self.telemetry.vsyncHz = rates.vsyncHz
            self.telemetry.decodedFps = isWebRTC ? webRTCReceiveFps : rates.decodedFps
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
                    droppedFrames: isWebRTC ? 0 : dropped,
                    decoderIsHw: isHw ? 1 : 0,
                    thermalState: UInt8(ProcessInfo.processInfo.thermalState.rawValue),
                    outputFlags: outputFlags,
                    outputWidth: outputWidth,
                    outputHeight: outputHeight,
                    vsyncHz: Float(rates.vsyncHz),
                    decodedFps: Float(isWebRTC ? webRTCReceiveFps : rates.decodedFps),
                    submittedFps: Float(rates.submittedFps),
                    lowPowerMode: ProcessInfo.processInfo.isLowPowerModeEnabled,
                    queueWaitUs: meanQueueWaitUs
                )
                self.sendClientStats(stats)
                if self.connectionPreferences.webRTC {
                    self.webRTC.sampleNetworkStats { [weak self] in self?.updateHudLabel() }
                }

                // Client-side OLED protection uses frames from the active transport.
                if self.isOledBlackActive && receivedFrame && !self.hostRequestedOledBlack {
                    self.wakeFromOledBlack()
                } else if self.oledProtectEnabled && !self.isOledBlackActive && idleDuration > self.oledIdleTimeoutSec {
                    self.isOledBlackActive = true
                    self.renderer?.setOledBlack(true)
                    self.updateWebRTCVideoVisibility()
                }
            }
            self.updateHudLabel()
        }
    }

    func updateDesktopCaptureState(_ state: TxdrDesktopCaptureState) {
        guard !manuallyDisconnected, desktopCapturePaused != (state == .paused) else { return }
        desktopCapturePaused = state == .paused
        if desktopCapturePaused {
            closeDeviceKeyboard()
            view.bringSubviewToFront(idleCard)
            view.bringSubviewToFront(pillButton)
            hostRequestedOledBlack = false
            wakeFromOledBlack()
        }
        idleCard.isHidden = telemetry.connected && !desktopCapturePaused
        updateInputForwarding()
        refreshLocalizedTexts()
    }

    private var localizedConnectionStatus: String {
        connectionPreferences.webRTC
            ? WebRTCRemoteClient.localizedStatus(telemetry.statusText, chinese: isChinese)
            : telemetry.statusText
    }

    private func refreshLocalizedTexts() {
        displayPickerState?.connectionStatus = localizedConnectionStatus
        let native = UIScreen.main.nativeBounds
        let w = Int(max(native.width, native.height))
        let h = Int(min(native.width, native.height))
        let hz = UIScreen.main.maximumFramesPerSecond
        if manuallyDisconnected {
            idleTitleLabel.text = awaitingDisconnect
                ? (isChinese ? "正在断开连接" : "Disconnecting Display")
                : (isChinese ? "TetherXDR · 已手动断开" : "TetherXDR · Disconnected")
            idleSubLabel.text = awaitingDisconnect
                ? (isChinese ? "正在等待 Windows 撤除扩展显示屏。" : "Waiting for Windows to remove the extended display.")
                : (disconnectMessage.map { $0 + "\n" } ?? "") +
                    (isChinese ? "需要恢复时，选择 XDR → 重新连接。" : "Choose Reconnect in the XDR menu to resume.")
        } else if desktopCapturePaused {
            idleTitleLabel.text = isChinese ? "Windows 需要本机操作" : "Action Needed on Windows"
            idleSubLabel.text = isChinese
                ? "请在 Windows 电脑上处理权限提示或返回桌面。串流将自动恢复。"
                : "Respond to the permission prompt or return to the desktop on your Windows PC. Streaming resumes automatically."
        } else if connectionPreferences.wireless {
            idleTitleLabel.text = isChinese ? "TetherXDR · 无线连接" : "TetherXDR · Wireless"
            let route = connectionPreferences.isTailscaleAddress ? "Tailscale" :
                connectionPreferences.viaRelay ? (isChinese ? "跨网中继" : "Internet relay") :
                (isChinese ? "直连" : "Direct")
            idleSubLabel.text = isChinese
                ? "\(route) · \(connectionPreferences.address)\n状态：\(localizedConnectionStatus)"
                : "\(route) · \(connectionPreferences.address)\nStatus: \(localizedConnectionStatus)"
        } else if isChinese {
            idleTitleLabel.text = "TetherXDR · 等待有线连接"
            idleSubLabel.text = """
            已就绪（原生 \(w)×\(h) @ \(hz)Hz · Ultra Retina XDR）
            请用支持数据传输的 USB-C 线连接 Windows 电脑并启动 TetherXDR。
            三指或四指双击可执行自定义操作，可在设置中分别绑定或关闭。拖动 XDR 按钮可移动位置。
            当前状态：\(localizedConnectionStatus)
            """
        } else {
            idleTitleLabel.text = "TetherXDR · Ready for Wired Link"
            idleSubLabel.text = """
            Native \(w)×\(h) @ \(hz)Hz · Ultra Retina XDR
            Connect your Windows PC with USB-C / Thunderbolt cable and launch TetherXDR.
            Double-tap with three or four fingers to run custom actions. Bind or disable each in Settings. Drag XDR to move it.
            Status: \(localizedConnectionStatus)
            """
        }
        refreshOverlayLabels()
        mouseModeOverlay.localize(chinese: isChinese)
        updateGlassAppearance()
        updateHudLabel()
    }

    private func transportLabel(_ active: UInt8) -> String {
        switch active {
        case 2: return "Wired NIC"
        case 3: return connectionPreferences.isTailscaleAddress ? "Tailscale" :
            (isChinese ? "无线直连" : "Wireless Direct")
        case 4: return isChinese ? "跨网中继" : "Wireless Relay"
        case 5: return isChinese ? "WebRTC 直连" : "WebRTC Direct"
        case 6: return isChinese ? "WebRTC · TURN 中继" : "WebRTC · TURN relay"
        case 7: return "WebRTC"
        default: return "USB usbmuxd"
        }
    }

    private var measuredTransportLabel: String {
        guard connectionPreferences.webRTC, let path = webRTC.selectedPath else { return telemetry.transportLabel }
        switch path {
        case .lan: return isChinese ? "WebRTC · LAN 直连" : "WebRTC · LAN direct"
        case .direct: return isChinese ? "WebRTC · UDP 直连" : "WebRTC · UDP direct"
        case .turn: return isChinese ? "WebRTC · TURN 中继" : "WebRTC · TURN relay"
        case .tailscale: return "WebRTC · Tailscale"
        }
    }

    private var adaptiveLinkStatus: String? {
        guard connectionPreferences.webRTC, let state = telemetry.adaptationState else { return nil }
        let status: String
        switch state {
        case .probing: status = isChinese ? "自适应：探测带宽" : "Adaptive: probing bandwidth"
        case .stable: status = isChinese ? "自适应：稳定" : "Adaptive: stable"
        case .congestion: status = isChinese ? "自适应：拥塞降档" : "Adaptive: reducing for congestion"
        case .recovering: status = isChinese ? "自适应：逐步升档" : "Adaptive: increasing gradually"
        case .stale: status = isChinese ? "自适应：等待网络反馈" : "Adaptive: waiting for feedback"
        }
        let sendFPS = telemetry.adaptiveSendFPS.map { " · \($0) FPS" } ?? ""
        return status + sendFPS
    }

    private func updateHudLabel() {
        guard hudVisible || editingHudPosition else {
            hudContainer.isHidden = true
            return
        }
        let text = performanceHUDText() ??
            (editingHudPosition ? (isChinese ? "性能浮窗" : "Performance HUD") : nil)
        let hidden = text == nil
        guard hudLabel.text != text || hudContainer.isHidden != hidden else { return }
        hudLabel.text = text
        hudContainer.isHidden = hidden
        view.setNeedsLayout()
    }

    private func performanceHUDText() -> String? {
        func text(_ zh: String, _ en: String) -> String { isChinese ? zh : en }
        func decimal(_ value: Double, places: Int = 0) -> String {
            value.formatted(.number.precision(.fractionLength(places)).grouping(.never))
        }
        func ms(_ label: String, _ value: Double) -> String { "\(label) \(decimal(value, places: 1)) ms" }

        let process = ProcessInfo.processInfo
        let thermal: String
        switch process.thermalState {
        case .nominal: thermal = text("正常", "Nominal")
        case .fair: thermal = text("偏热", "Fair")
        case .serious: thermal = text("高温", "Serious")
        case .critical: thermal = text("过热", "Critical")
        @unknown default: thermal = text("未知", "Unknown")
        }
        let lowPower = process.isLowPowerModeEnabled ? text("开启", "On") : text("关闭", "Off")
        let deviceLine = hudMetrics.line([
            (.thermalState, text("温度 \(thermal)", "Thermal \(thermal)")),
            (.lowPowerMode, text("低电量模式 \(lowPower)", "Low Power Mode \(lowPower)"))
        ])

        if !telemetry.connected {
            let status = manuallyDisconnected ? text("已暂停连接", "Connection paused")
                : connectionPreferences.isTailscaleAddress ? text("等待 Tailscale 连接", "Waiting for Tailscale")
                : connectionPreferences.wireless ? text("等待无线连接", "Waiting for wireless connection")
                : telemetry.statusText.hasPrefix("Listening :") ? telemetry.statusText
                : text("监听有线端口", "Listening for wired connection")
            let lines = [hudMetrics.line([(.connection, "TetherXDR · \(status)")]), deviceLine].compactMap { $0 }
            return lines.isEmpty ? nil : lines.joined(separator: "\n")
        }
        let chroma = (telemetry.chromaMode == .dualHw444BaseY || telemetry.chromaMode == .dualHw444ChromaUV) ? "4:4:4" : "4:2:0"
        let tenBit = telemetry.codec == .hevc10Bit || telemetry.codec == .av110Bit
        let colorStr: String
        switch telemetry.colorSpace {
        case .srgbRec709: colorStr = "sRGB"
        case .displayP3Sdr: colorStr = tenBit ? "10-bit P3" : "P3"
        case .bt2020PqHdr10: colorStr = tenBit ? "HDR10" : "HDR"
        }
        let decTag = [telemetry.isHardwareDecode ? "HW" : "SW", telemetry.decodedFormat]
            .filter { !$0.isEmpty }.joined(separator: " ")
        let linkSource = activeTransport == 2 ? text("Windows 网卡", "Windows NIC") : text("Windows USB 端口", "Windows USB port")
        let linkRate: String
        if telemetry.negotiatedRateState == 2 {
            linkRate = text("\(linkSource) ≥\(telemetry.negotiatedRateMbps) Mb/s 级", "\(linkSource) ≥\(telemetry.negotiatedRateMbps) Mb/s class")
        } else if telemetry.negotiatedRateState == 1 {
            linkRate = "\(linkSource) \(telemetry.negotiatedRateMbps) Mb/s"
        } else {
            linkRate = text("协商速率未提供", "PHY rate unavailable")
        }
        let cableRate = telemetry.physicalCapabilityKnown
            ? text("线材 \(telemetry.physicalRateMbps) Mb/s", "\(telemetry.physicalRateMbps) Mb/s cable")
            : text("线材能力未知", "Cable capability unknown")
        let measured = telemetry.hasLinkDiagnostics ? telemetry.measuredPayloadMbps : telemetry.bitrateMbps
        let hostFPS = telemetry.hostOutputFps > 0 ? "\(decimal(telemetry.hostOutputFps)) FPS" : "—"
        statsLock.lock()
        let presentedWidth = telemetry.presentedWidth
        let presentedHeight = telemetry.presentedHeight
        statsLock.unlock()
        let presentedSize = presentedWidth > 0 && presentedHeight > 0 ? "\(presentedWidth)×\(presentedHeight)" : "—"
        let isWebRTC = connectionPreferences.webRTC
        let traffic = hudMetrics[.sessionTraffic] ? (isWebRTC ? webRTC.sessionTrafficBytes : server.sessionTrafficBytes) : nil
        let trafficText = traffic.map { ByteCountFormatter.string(fromByteCount: Int64(clamping: $0), countStyle: .decimal) } ?? "—"
        let rtt = isWebRTC ? webRTC.roundTripMs : telemetry.tcpRoundTripMs
        let latencyText = rtt.map { "\(decimal($0, places: 1)) ms" } ?? "—"
        let loss = isWebRTC ? webRTC.videoPacketLossPercent : telemetry.tcpRetransmitPercent
        let lossText = loss.map { "\(decimal($0, places: 2))%" } ?? "—"
        let measuredPresentation = !isWebRTC || telemetry.webRTCPresentationMeasured
        let presentationFPS = measuredPresentation ? decimal(telemetry.fps) : "—"
        let lines = [
            hudMetrics.line([
                (.syncRate, text("同步 \(decimal(telemetry.vsyncHz)) Hz", "VSync \(decimal(telemetry.vsyncHz)) Hz")),
                (.presentedFPS, measuredPresentation
                    ? text("呈现 \(presentationFPS) FPS", "Presented \(presentationFPS) FPS")
                    : text("接收 \(decimal(telemetry.decodedFps)) FPS", "Received \(decimal(telemetry.decodedFps)) FPS")),
                (.hostFPS, text("主机 \(hostFPS)", "Host \(hostFPS)"))
            ]),
            hudMetrics.line([
                (.streamSize, text("串流 \(telemetry.width)×\(telemetry.height)", "Stream \(telemetry.width)×\(telemetry.height)")),
                (.streamColor, colorStr),
                (.streamChroma, chroma),
                (.configuredRefresh, text("配置 \(telemetry.refreshHz) Hz", "Configured \(telemetry.refreshHz) Hz"))
            ]),
            hudMetrics.line([
                (.decoder, text("解码器 \(decTag)", "Decoder \(decTag)")),
                (.pipelineFPS, isWebRTC
                    ? text("WebRTC 收到/呈现/主机 \(decimal(telemetry.decodedFps))/\(presentationFPS)/\(decimal(telemetry.hostOutputFps)) FPS",
                           "WebRTC recv/present/host \(decimal(telemetry.decodedFps))/\(presentationFPS)/\(decimal(telemetry.hostOutputFps)) FPS")
                    : text("解码/提交 \(decimal(telemetry.decodedFps))/\(decimal(telemetry.submittedFps)) FPS",
                           "Decoded/submitted \(decimal(telemetry.decodedFps))/\(decimal(telemetry.submittedFps)) FPS")),
                (.presentedSize, text("已呈现 \(presentedSize)", "Presented size \(presentedSize)"))
            ]),
            hudMetrics.line([
                (.connection, measuredTransportLabel),
                (.measuredBitrate, text("实发 \(decimal(measured, places: 1)) Mb/s", "Sent \(decimal(measured, places: 1)) Mb/s")),
                (.targetBitrate, text("目标 \(decimal(telemetry.targetBitrateMbps)) Mb/s", "Target \(decimal(telemetry.targetBitrateMbps)) Mb/s"))
            ]),
            hudMetrics.line([
                (.linkAdaptation, adaptiveLinkStatus),
                (.measuredBitrate, isWebRTC ? webRTC.receivedVideoMbps.map {
                    text("收视频 \(decimal($0, places: 1)) Mb/s", "Video received \(decimal($0, places: 1)) Mb/s")
                } : nil)
            ]),
            hudMetrics.line([(.negotiatedRate, activeTransport < 3 ? linkRate : nil),
                             (.cable, activeTransport < 3 ? cableRate : nil)]),
            hudMetrics.line([
                (.sessionTraffic, text("已用流量 \(trafficText)", "Data used \(trafficText)")),
                (.connectionLatency, text("往返 \(latencyText)", "RTT \(latencyText)")),
                (.packetLoss, isWebRTC ? text("视频丢包 \(lossText)", "Video packet loss \(lossText)")
                    : text("TCP 下行重传 \(lossText)", "TCP downlink retransmissions \(lossText)"))
            ]),
            hudMetrics[.outputVerdict] ? performanceOutputStatus() : nil,
            hudMetrics.line([
                (.capture, ms(text("采集", "Cap"), telemetry.captureMs)),
                (.convert, ms(text("转换", "Conv"), telemetry.convertMs)),
                (.encode, ms(text("编码", "Enc"), telemetry.encodeMs)),
                (.transfer, ms(text("传输", "Net"), telemetry.transferMs))
            ]),
            hudMetrics.line([
                (.decode, isWebRTC ? webRTC.videoDecodeMs.map { ms(text("解码", "Dec"), $0) } : ms(text("解码", "Dec"), telemetry.decodeMs)),
                (.queue, isWebRTC ? webRTC.receiveBufferMs.map { ms(text("接收缓冲", "Jitter buffer"), $0) } : ms(text("排队", "Queue"), telemetry.queueWaitMs)),
                (.render, ms(text("渲染", "Ren"), telemetry.renderMs)),
                (.total, isWebRTC ? nil : ms(text("合计", "Total"), telemetry.totalMs))
            ]),
            deviceLine
        ].compactMap { $0 }
        return lines.isEmpty ? nil : lines.joined(separator: "\n")
    }

    private func performanceOutputStatus() -> String {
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
        return verdictState == 0
            ? (isChinese ? "输出状态：证据不足" : "Output status: insufficient evidence")
            : verdictState == 2
                ? (isChinese ? "完全输出：原生分辨率 · 120Hz · ≥114 FPS · 10-bit P3/宽色域元数据 · 双流 4:4:4 已呈现；面板扫描与色准未测" : "Full output: native resolution · 120Hz · ≥114 FPS · 10-bit P3/wide-gamut metadata · dual-stream 4:4:4 presented; panel scanout and calibration not measured")
                : "\(isChinese ? "限制输出" : "Limited output"): \(outputLimits.joined(separator: " / "))"

    }
}

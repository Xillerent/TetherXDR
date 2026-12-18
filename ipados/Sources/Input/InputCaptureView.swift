import UIKit
import QuartzCore

/// Full-screen Metal display surface + 240Hz Apple Pencil Pro & 10-finger multi-touch capture.
final class DisplayMetalTouchView: UIView, UIPencilInteractionDelegate {
    override class var layerClass: AnyClass { CAMetalLayer.self }
    var metalLayer: CAMetalLayer { layer as! CAMetalLayer }

    var palmRejectionEnabled: Bool = true
    /// Taps are opt-in; dragging uses relative mouse movement.
    var gameTouchClickEnabled: Bool = false {
        didSet { if oldValue != gameTouchClickEnabled { gameTouch = nil } }
    }
    var gameMappingTouchEnabled: Bool = false {
        didSet { if oldValue != gameMappingTouchEnabled { updateDirectMouseRouting() } }
    }
    var gameRelativeMouseEnabled = false
    var mouseTrackpadEnabled = false {
        didSet { if oldValue != mouseTrackpadEnabled { updateDirectMouseRouting() } }
    }
    var mouseTrackpadSensitivity = MouseModeSettings.defaultSensitivity
    private var routesDirectTouchToMouse: Bool { mouseTrackpadEnabled || gameMappingTouchEnabled }
    private var inputCaptureEnabled = false
    /// When enabled, favor the latest Pencil position for the live WebRTC path.
    /// Wired and wireless transports keep the complete coalesced history.
    var lowLatencyPencil = false
    /// When enabled, forward the external keyboard's Control modifier with Pencil samples.
    /// Defaults off so existing input behavior is unchanged until the setting is wired on.
    var ctrlPencilMaskEnabled: Bool = false
    /// Windows-side ZBrush pressure multiplier, encoded independently of Ctrl mask mode.
    var zBrushPressurePercent: Int = TxdrPenModifierFlags.defaultZBrushPressurePercent
    /// Global Windows Ink pressure gain, persisted independently from ZBrush tuning.
    var squeezeAction: UInt32 = 2     // 2=RightClick (customizable)
    var doubleTapAction: UInt32 = 1   // 1=ToggleEraser (customizable)
    var onPenEvent: ((TxdrPenEvent) -> Void)?
    var onTouchBatch: (([TxdrTouchPoint], Bool) -> Void)?
    var onMouseEvent: ((TxdrMouseEvent) -> Void)?
    var onMouseRelative: ((TxdrMouseDelta) -> Void)?
    var shouldForwardMouseAt: ((CGPoint) -> Bool)?
    private(set) var mouseInputEnabled = false
    var pencilCursorSettings: PencilCursorSettings {
        get { pencilCursorOverlay.settings }
        set { pencilCursorOverlay.settings = newValue }
    }

    // The display controller hosts this above the sibling WebRTC video view.
    // Keeping it inside this view would put it behind WebRTC's noninteractive overlay.
    let pencilCursorOverlay = PencilCursorView(frame: .zero)
    private lazy var pencilHover = UIHoverGestureRecognizer(target: self, action: #selector(handleHover(_:)))
    private lazy var mouseHover = UIHoverGestureRecognizer(target: self, action: #selector(handleMouseHover(_:)))
    private var activeMouseTouches = Set<ObjectIdentifier>()
    struct GameTouchGesture {
        let origin: CGPoint
        let threshold: CGFloat
        let gain: CGFloat
        private var lastPoint: CGPoint?
        var hasDragged: Bool { lastPoint != nil }

        init(origin: CGPoint, threshold: CGFloat, gain: CGFloat) {
            self.origin = origin
            self.threshold = threshold
            self.gain = gain
        }

        mutating func move(to point: CGPoint) -> TxdrMouseDelta? {
            if !hasDragged {
                let dx = point.x - origin.x
                let dy = point.y - origin.y
                guard dx * dx + dy * dy >= threshold * threshold else { return nil }
            }
            let previous = lastPoint ?? origin
            lastPoint = point
            // Round accumulated travel so fractional sensitivity survives small successive samples.
            let x = ((point.x - origin.x) * gain).rounded() - ((previous.x - origin.x) * gain).rounded()
            let y = ((point.y - origin.y) * gain).rounded() - ((previous.y - origin.y) * gain).rounded()
            let dx = Int16(clamping: Int(x))
            let dy = Int16(clamping: Int(y))
            return dx == 0 && dy == 0 ? nil : TxdrMouseDelta(dx: dx, dy: dy)
        }
    }
    private var gameTouch: (id: ObjectIdentifier, gesture: GameTouchGesture)?
    private var gameTouchContacts = Set<ObjectIdentifier>()
    private var lastMouseEvent: TxdrMouseEvent?
    private var virtualMouseMask: UInt8 = 0
    private var physicalMouseMask: UInt8 = 0
    // iPadOS supplies absolute coordinates when pointer lock is unavailable.
    var useSystemPointer: (() -> Bool)?

    func setPeripheralButtons(_ mask: UInt8) {
        guard mouseInputEnabled, mask != physicalMouseMask else { return }
        physicalMouseMask = mask & 0x1f
        activeMouseTouches.removeAll(keepingCapacity: true)
        let event = TxdrMouseEvent(x: .nan, y: .nan, buttons: physicalMouseMask | virtualMouseMask)
        guard event.buttons != lastMouseEvent?.buttons else { return }
        lastMouseEvent = event
        onMouseEvent?(event)
    }
    private var activePencilTouch: ObjectIdentifier?
    private var pendingHover: TxdrPenEvent?
    private var pendingPencilLeave: DispatchWorkItem?

    private var activeFingerMap: [ObjectIdentifier: UInt32] = [:]
    private var activeFingerPoints: [UInt32: TxdrTouchPoint] = [:]
    private var palmRejectedFingerTouches = Set<ObjectIdentifier>()
    private var nextFingerId: UInt32 = 1
    private var lastPencilTime: CFTimeInterval = 0
    private var isEraserToggled: Bool = false
    private var lastPenEvent: TxdrPenEvent?
    private var penInContact: Bool = false
    private var forwardedPenInContact = false
    private var pressureBuffer = PencilPressureBuffer()
    private var pressureFlush: DispatchWorkItem?
    private var pressureDeadline: TimeInterval?
    private let tracePencilPressure = UserDefaults.standard.bool(forKey: "TetherXDR.tracePencilPressure")

    override init(frame: CGRect) {
        super.init(frame: frame)
        commonSetup()
    }

    required init?(coder: NSCoder) {
        super.init(coder: coder)
        commonSetup()
    }

    private func commonSetup() {
        backgroundColor = .black
        isMultipleTouchEnabled = true
        // This view covers the whole display. Exclusive touch can prevent sibling
        // controls (for example, the settings pill) from receiving touches.
        isExclusiveTouch = false
        contentScaleFactor = UIScreen.main.nativeScale

        // Apple Pencil Pro Hover (altitude, azimuth, rollAngle, zOffset)
        pencilHover.allowedTouchTypes = [NSNumber(value: UITouch.TouchType.pencil.rawValue)]
        pencilHover.isEnabled = inputCaptureEnabled
        addGestureRecognizer(pencilHover)
        mouseHover.allowedTouchTypes = [NSNumber(value: UITouch.TouchType.indirectPointer.rawValue)]
        mouseHover.cancelsTouchesInView = false
        mouseHover.delaysTouchesBegan = false
        mouseHover.delaysTouchesEnded = false
        addGestureRecognizer(mouseHover)
        // Apple Pencil Pro Squeeze & Double-Tap interaction
        let pencilInteraction = UIPencilInteraction()
        pencilInteraction.delegate = self
        addInteraction(pencilInteraction)

    }

    private func pencilModifierBits(for event: UIEvent? = nil, includePressurePercent: Bool = false) -> UInt32 {
        var bits: UInt32 = 0
        if ctrlPencilMaskEnabled {
            bits |= TxdrPenModifierFlags.zBrushMaskEnabled
        }
        if ctrlPencilMaskEnabled && event?.modifierFlags.contains(.control) == true {
            bits |= TxdrPenModifierFlags.control
        }
        bits = TxdrPenModifierFlags.globalPressurePercent(GlobalPencilPressureSettings.load(), combinedWith: bits)
        if includePressurePercent {
            bits = TxdrPenModifierFlags.pressurePercent(zBrushPressurePercent, combinedWith: bits)
        }
        return bits
    }

    func setInputCaptureEnabled(_ enabled: Bool) {
        guard inputCaptureEnabled != enabled else { return }
        inputCaptureEnabled = enabled
        pencilHover.isEnabled = enabled && !routesDirectTouchToMouse
        if !enabled {
            releaseMouseButtons()
            gameTouch = nil
            gameTouchContacts.removeAll()
            resetDirectInput()
        }
    }

    private func updateDirectMouseRouting() {
        gameTouch = nil
        if routesDirectTouchToMouse { resetDirectInput() }
        pencilHover.isEnabled = inputCaptureEnabled && !routesDirectTouchToMouse
    }

    private func resetDirectInput() {
        pencilCursorOverlay.reset()
        activePencilTouch = nil
        pendingHover = nil
        cancelPendingPencilLeave()
        discardQueuedPressure()
        if forwardedPenInContact {
            cancelForwardedPencil()
        } else {
            finishPencilRange()
        }
        let cancelledPoints = activeFingerPoints.values.map { point -> TxdrTouchPoint in
            var cancelled = point
            cancelled.state = 4
            return cancelled
        }
        if !cancelledPoints.isEmpty {
            onTouchBatch?(cancelledPoints, false)
        }
        activeFingerMap.removeAll(keepingCapacity: true)
        activeFingerPoints.removeAll(keepingCapacity: true)
        palmRejectedFingerTouches.removeAll(keepingCapacity: true)
        lastPencilTime = 0
        penInContact = false
        lastPenEvent = nil
    }

    func setMouseInputEnabled(_ enabled: Bool) {
        guard mouseInputEnabled != enabled else { return }
        if !enabled {
            releaseMouseButtons()
            lastMouseEvent = nil
        }
        mouseInputEnabled = enabled
    }

    /// Button-only snapshots preserve the host cursor and any held physical buttons.
    func sendVirtualMouseButtons(_ buttons: UInt8) {
        guard mouseInputEnabled else { return }
        let mask = buttons & 0x1f
        guard virtualMouseMask != mask else { return }
        virtualMouseMask = mask
        let event = TxdrMouseEvent(x: .nan, y: .nan, buttons: mask | physicalMouseMask)
        guard lastMouseEvent?.buttons != event.buttons else { return }
        lastMouseEvent = event
        onMouseEvent?(event)
    }

    @objc private func handleMouseHover(_ recognizer: UIHoverGestureRecognizer) {
        guard useSystemPointer?() == true, inputCaptureEnabled, mouseInputEnabled, activeMouseTouches.isEmpty else { return }
        switch recognizer.state {
        case .began, .changed:
            let point = recognizer.location(in: self)
            sendMouseEvent(at: point, buttons: 0)
        case .ended, .cancelled, .failed:
            // The protocol has absolute position and button state but no range bit.
            // Keep the last position; the next hover sample resumes normally.
            break
        default:
            break
        }
    }

    private func sendMouseEvent(at point: CGPoint, buttons: UInt8, fromCapturedTouch: Bool = false) {
        guard mouseInputEnabled, bounds.width > 0, bounds.height > 0,
              (fromCapturedTouch || (shouldForwardMouseAt?(point) ?? true)) else { return }
        let scale = max(contentScaleFactor, 1)
        let pixelPoint = CGPoint(x: (point.x * scale).rounded() / scale,
                                 y: (point.y * scale).rounded() / scale)
        let x = Float(min(max(pixelPoint.x / bounds.width, 0), 1))
        let y = Float(min(max(pixelPoint.y / bounds.height, 0), 1))
        physicalMouseMask = buttons & 0x1f
        let event = TxdrMouseEvent(x: x, y: y, buttons: physicalMouseMask | virtualMouseMask)
        guard event != lastMouseEvent else { return }
        lastMouseEvent = event
        onMouseEvent?(event)
    }

    func handleGameTouch(_ id: ObjectIdentifier, at point: CGPoint, phase: UInt16) {
        if phase == 3 || phase == 4 {
            gameTouchContacts.remove(id)
        } else {
            gameTouchContacts.insert(id)
        }
        guard routesDirectTouchToMouse, inputCaptureEnabled, mouseInputEnabled else { return }
        if phase == 1 {
            if gameTouch == nil {
                let percentage = mouseTrackpadEnabled ? mouseTrackpadSensitivity : Double(GameSwipeSensitivity.load())
                let gain = CGFloat(percentage / 100)
                gameTouch = (id, GameTouchGesture(origin: point, threshold: mouseTrackpadEnabled ? 4 : 12, gain: gain))
            }
            return
        }
        guard var contact = gameTouch, contact.id == id else { return }
        if phase == 4 {
            gameTouch = nil
            return
        }
        let movement = contact.gesture.move(to: point)
        gameTouch = phase == 3 ? nil : contact
        if let movement, mouseTrackpadEnabled || gameRelativeMouseEnabled {
            onMouseRelative?(movement)
        }
        guard phase == 3, mouseTrackpadEnabled || gameTouchClickEnabled, !contact.gesture.hasDragged,
              bounds.width > 0, bounds.height > 0 else { return }

        let buttons = (physicalMouseMask | virtualMouseMask) & 0x1f
        guard buttons & 1 == 0 else { return }
        let (x, y): (Float, Float) = mouseTrackpadEnabled ? (.nan, .nan) : normalize(point: point)
        onMouseEvent?(TxdrMouseEvent(x: x, y: y, buttons: buttons | 1))
        // Current hosts support a button-only release so the tap moves at most once.
        let release = mouseTrackpadEnabled || gameRelativeMouseEnabled
            ? TxdrMouseEvent(x: .nan, y: .nan, buttons: buttons)
            : TxdrMouseEvent(x: x, y: y, buttons: buttons)
        lastMouseEvent = release
        onMouseEvent?(release)
    }

    private func releaseMouseButtons() {
        virtualMouseMask = 0
        physicalMouseMask = 0
        guard let lastMouseEvent, lastMouseEvent.buttons != 0 else {
            activeMouseTouches.removeAll(keepingCapacity: true)
            return
        }
        if !lastMouseEvent.x.isFinite || !lastMouseEvent.y.isFinite {
            let event = TxdrMouseEvent(x: .nan, y: .nan, buttons: 0)
            self.lastMouseEvent = event
            onMouseEvent?(event)
            activeMouseTouches.removeAll(keepingCapacity: true)
            return
        }
        sendMouseEvent(at: CGPoint(x: CGFloat(lastMouseEvent.x) * bounds.width,
                                   y: CGFloat(lastMouseEvent.y) * bounds.height), buttons: 0,
                        fromCapturedTouch: true)
        activeMouseTouches.removeAll(keepingCapacity: true)
    }

    // MARK: - Apple Pencil Pro Hover
    @objc private func handleHover(_ recognizer: UIHoverGestureRecognizer) {
        processPencilHover(state: recognizer.state, point: recognizer.location(in: self),
                           altitude: recognizer.altitudeAngle, azimuth: recognizer.azimuthUnitVector(in: self),
                           roll: recognizer.rollAngle, height: recognizer.zOffset)
    }

    func processPencilHover(state: UIGestureRecognizer.State, point: CGPoint,
                            altitude: CGFloat, azimuth: CGVector, roll: CGFloat, height: CGFloat) {
        // UIKit can deliver a hover transition at the same time as a contact.
        // The touch stream owns the stroke until its actual end/cancel.
        guard inputCaptureEnabled, !routesDirectTouchToMouse, activePencilTouch == nil else { return }
        let hovering = updatePencilHoverCursor(state: state, point: point)
        let norm = normalize(point: point)
        let (tiltX, tiltY) = computeTiltDegrees(altitude: Float(altitude), azVec: azimuth)
        let rollDeg = normalizedDegrees(Float(roll) * 180.0 / .pi)

        let ev = TxdrPenEvent(
            normX: norm.x,
            normY: norm.y,
            pressure: 0,
            tiltXDeg: tiltX,
            tiltYDeg: tiltY,
            rollDeg: rollDeg,
            hoverZ: Float(height),
            state: hovering ? 0 : 5,
            buttons: isEraserToggled ? (1 << 1) : 0,
            actionCode: 0,
            modifiers: pencilModifierBits()
        )
        pendingHover = ev
        forwardPendingHover()
    }

    @discardableResult
    func updatePencilHoverCursor(state: UIGestureRecognizer.State, point: CGPoint) -> Bool {
        guard inputCaptureEnabled, activePencilTouch == nil else { return false }
        let hovering = (state == .began || state == .changed) && bounds.contains(point)
        if hovering {
            pencilCursorOverlay.update(point: point, inContact: false, from: self)
            lastPencilTime = CACurrentMediaTime()
        } else {
            pencilCursorOverlay.reset()
        }
        return hovering
    }

    private func forwardPendingHover() {
        guard pressureBuffer.isEmpty, activePencilTouch == nil, let event = pendingHover else { return }
        pendingHover = nil
        cancelPendingPencilLeave()
        if event.state == 5 {
            finishPencilRange()
            return
        }
        lastPenEvent = event
        onPenEvent?(event)
    }

    private func cancelPendingPencilLeave() {
        pendingPencilLeave?.cancel()
        pendingPencilLeave = nil
    }

    private func finishPencilRange() {
        guard var event = lastPenEvent, event.state == 0 || event.state == 3 else { return }
        // An ended hover recognizer can report a default or out-of-bounds location.
        // Leave where the last hover or stroke was actually sent.
        event.state = 5
        event.pressure = 0
        lastPenEvent = event
        onPenEvent?(event)
    }

    private func waitForHoverAfterLift() {
        cancelPendingPencilLeave()
        let leave = DispatchWorkItem { [weak self] in
            guard let self else { return }
            self.pendingPencilLeave = nil
            self.finishPencilRange()
        }
        pendingPencilLeave = leave
        // UIKit delivers contact and hover separately. Give a fresh hover time
        // to arrive, without reading the recognizer's cached location after Up.
        DispatchQueue.main.asyncAfter(deadline: .now() + .milliseconds(75), execute: leave)
    }

    // MARK: - Apple Pencil Pro Squeeze & Double-Tap
    func pencilInteractionDidTap(_ interaction: UIPencilInteraction) {
        guard inputCaptureEnabled, !routesDirectTouchToMouse else { return }
        if doubleTapAction == 1 {
            isEraserToggled.toggle()
        }
        let ev = TxdrPenEvent(
            normX: -1, normY: -1, pressure: 0,
            tiltXDeg: 0, tiltYDeg: 0, rollDeg: 0, hoverZ: 0,
            state: 0,
            buttons: (1 << 3) | (isEraserToggled ? (1 << 1) : 0),
            actionCode: doubleTapAction,
            modifiers: pencilModifierBits()
        )
        onPenEvent?(ev)
    }

    func pencilInteraction(_ interaction: UIPencilInteraction, didReceiveSqueeze squeeze: UIPencilInteraction.Squeeze) {
        guard inputCaptureEnabled, !routesDirectTouchToMouse else { return }
        guard squeeze.phase == .ended else { return }
        if squeezeAction == 1 {
            isEraserToggled.toggle()
        }
        let ev = TxdrPenEvent(
            normX: -1, normY: -1, pressure: 0,
            tiltXDeg: 0, tiltYDeg: 0, rollDeg: 0, hoverZ: 0,
            state: 0,
            buttons: (1 << 2) | (isEraserToggled ? (1 << 1) : 0),
            actionCode: squeezeAction,
            modifiers: pencilModifierBits()
        )
        onPenEvent?(ev)
    }

    // MARK: - 240Hz Coalesced Pencil & Multi-Touch
    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) {
        processTouches(touches, phaseState: 1, event: event)
    }

    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) {
        processTouches(touches, phaseState: 2, event: event)
    }

    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) {
        processTouches(touches, phaseState: 3, event: event)
    }

    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) {
        processTouches(touches, phaseState: 4, event: event)
    }

    override func touchesEstimatedPropertiesUpdated(_ touches: Set<UITouch>) {
        guard inputCaptureEnabled, !pressureBuffer.isEmpty else { return }
        for touch in touches where touch.type == .pencil {
            if let index = touch.estimationUpdateIndex?.intValue,
               !touch.estimatedProperties.contains(.force) {
                pressureBuffer.correctPressure(estimationID: index, pressure: normalizedPressure(touch))
            }
        }
        forwardQueuedPressure(now: CACurrentMediaTime())
    }

    private func normalizedPressure(_ touch: UITouch) -> Float {
        let limit = touch.maximumPossibleForce > 0 ? touch.maximumPossibleForce : 1.0
        return Float(min(max(touch.force / limit, 0.0), 1.0))
    }

    private func cancelForwardedPencil() {
        if forwardedPenInContact, var cancel = lastPenEvent {
            cancel.state = 4
            cancel.pressure = 0
            sendPencilContact(cancel)
        }
    }

    func sendPencilContact(_ event: TxdrPenEvent) {
        lastPenEvent = event
        forwardedPenInContact = event.state == 1 || event.state == 2
        onPenEvent?(event)
        if event.state == 3 {
            waitForHoverAfterLift()
            if tracePencilPressure { logPencilPressure() }
        }
    }

    private func logPencilPressure() {
        NSLog("[TetherXDR] Pencil pressure buffered=%d corrected=%d fallback=%d",
              pressureBuffer.queuedCount, pressureBuffer.correctedCount, pressureBuffer.expiredCount)
    }

    private func discardQueuedPressure() {
        pressureFlush?.cancel()
        pressureFlush = nil
        pressureDeadline = nil
        pressureBuffer.reset()
    }

    private func forwardQueuedPressure(now: TimeInterval, flush: Bool = false) {
        for sample in pressureBuffer.drain(now: now, flush: flush) {
            sendPencilContact(sample)
        }
        forwardPendingHover()
        let next = pressureBuffer.nextDeadline
        guard pressureDeadline != next else { return }
        pressureFlush?.cancel()
        pressureFlush = nil
        pressureDeadline = next
        guard let next else { return }
        let release = DispatchWorkItem { [weak self] in
            guard let self, self.pressureDeadline == next else { return }
            self.pressureFlush = nil
            self.pressureDeadline = nil
            self.forwardQueuedPressure(now: CACurrentMediaTime())
        }
        pressureFlush = release
        DispatchQueue.main.asyncAfter(deadline: .now() + max(0, next - now), execute: release)
    }

    private func processTouches(_ touches: Set<UITouch>, phaseState: UInt16, event: UIEvent?) {
        guard inputCaptureEnabled else { return }
        var fingerPoints: [TxdrTouchPoint] = []
        let now = CACurrentMediaTime()

        for touch in touches {
            if touch.type == .indirectPointer {
                guard mouseInputEnabled, useSystemPointer?() == true else { continue }
                let id = ObjectIdentifier(touch)
                let point = touch.preciseLocation(in: self)
                let buttonMask = event?.buttonMask ?? []
                var buttons: UInt8 = 0
                if buttonMask.contains(.primary) { buttons |= 1 << 0 }
                if buttonMask.contains(.secondary) { buttons |= 1 << 1 }
                if buttonMask.contains(.button(3)) { buttons |= 1 << 2 }
                if buttonMask.contains(.button(4)) { buttons |= 1 << 3 }
                if buttonMask.contains(.button(5)) { buttons |= 1 << 4 }
                switch phaseState {
                case 1:
                    activeMouseTouches.insert(id)
                    sendMouseEvent(at: point, buttons: buttons, fromCapturedTouch: true)
                case 2:
                    guard activeMouseTouches.contains(id) else { continue }
                    sendMouseEvent(at: point, buttons: buttons, fromCapturedTouch: true)
                case 3:
                    guard activeMouseTouches.remove(id) != nil else { continue }
                    sendMouseEvent(at: point, buttons: activeMouseTouches.isEmpty ? 0 : buttons, fromCapturedTouch: true)
                case 4:
                    guard activeMouseTouches.remove(id) != nil else { continue }
                    sendMouseEvent(at: point, buttons: 0, fromCapturedTouch: true)
                default:
                    break
                }
            } else if (touch.type == .direct || touch.type == .pencil) &&
                        (routesDirectTouchToMouse || gameTouchContacts.contains(ObjectIdentifier(touch))) {
                handleGameTouch(ObjectIdentifier(touch), at: touch.preciseLocation(in: self), phase: phaseState)
            } else if touch.type == .pencil {
                let touchID = ObjectIdentifier(touch)
                if phaseState == 1 {
                    cancelPendingPencilLeave()
                    pendingHover = nil
                    activePencilTouch = touchID
                }
                // A finger-up or Move for a stroke cancelled during a display change
                // must not create a new contact on the new Windows display.
                guard activePencilTouch == touchID else { continue }
                lastPencilTime = now

                if phaseState == 4 {
                    activePencilTouch = nil
                    pencilCursorOverlay.reset()
                    discardQueuedPressure()
                    penInContact = false
                    cancelForwardedPencil()
                    continue
                }
                if lowLatencyPencil && (phaseState == 2 || phaseState == 3) {
                    // Do not let an estimated Down or prior Move hold the current
                    // position behind its pressure-correction timer. A later
                    // estimate may improve pressure, but can no longer improve
                    // the timeliness of this already-arrived position.
                    forwardQueuedPressure(now: now, flush: true)
                }
                if phaseState == 1 {
                    forwardQueuedPressure(now: now, flush: true)
                    cancelForwardedPencil()
                    pressureBuffer.reset()
                }

                // Reliable ordered WebRTC input must not replay an old Pencil
                // path after a scheduling burst. The current UITouch is the newest
                // sample and remains the exact Down/Up endpoint. Legacy transports
                // retain UIKit's full high-resolution sample history.
                let coalesced = lowLatencyPencil ? [] : (event?.coalescedTouches(for: touch) ?? [])
                let samples = coalesced.isEmpty ? [touch] : coalesced
                if phaseState == 3 {
                    activePencilTouch = nil
                    pencilCursorOverlay.reset()
                } else if let latest = samples.last {
                    pencilCursorOverlay.update(point: latest.preciseLocation(in: self), inContact: true, from: self)
                }
                let modifiers = pencilModifierBits(for: event, includePressurePercent: true)
                for (idx, sample) in samples.enumerated() {
                    let pt = sample.preciseLocation(in: self)
                    let norm = normalize(point: pt)
                    let pressure = normalizedPressure(sample)
                    let alt = Float(sample.altitudeAngle)
                    let azVec = sample.azimuthUnitVector(in: self)
                    let (tiltX, tiltY) = computeTiltDegrees(altitude: alt, azVec: azVec)
                    let rollDeg = normalizedDegrees(Float(sample.rollAngle) * 180.0 / .pi)

                    let sampleState: UInt16
                    if phaseState == 1 && idx > 0 {
                        sampleState = 2 // Coalesced samples after Down become Move
                    } else if phaseState == 3 && idx < samples.count - 1 {
                        sampleState = 2
                    } else {
                        sampleState = phaseState
                    }

                    let ev = TxdrPenEvent(
                        normX: norm.x,
                        normY: norm.y,
                        pressure: sampleState == 3 ? 0 : pressure,
                        tiltXDeg: tiltX,
                        tiltYDeg: tiltY,
                        rollDeg: rollDeg,
                        hoverZ: 0,
                        state: sampleState,
                        buttons: isEraserToggled ? (1 << 1) : 0,
                        actionCode: 0,
                        modifiers: modifiers
                    )
                    penInContact = sampleState == 1 || sampleState == 2
                    let updateID = (sampleState != 3 &&
                                    sample.estimatedPropertiesExpectingUpdates.contains(.force))
                        ? sample.estimationUpdateIndex?.intValue : nil
                    if (lowLatencyPencil && sampleState == 2) ||
                        (updateID == nil && pressureBuffer.isEmpty) {
                        sendPencilContact(ev)
                    } else {
                        pressureBuffer.append(ev, estimationID: updateID, now: now)
                    }
                }
                forwardQueuedPressure(now: now)
            } else if touch.type == .direct || touch.type == .indirectPointer {
                // Palm rejection while pencil is active or within 250ms grace window
                // A missing hover leave must not block direct touches indefinitely.
                let palmActive = touch.type == .direct && palmRejectionEnabled &&
                    (penInContact || now - lastPencilTime < 0.25)
                let key = ObjectIdentifier(touch)
                let isTerminal = phaseState == 3 || phaseState == 4
                if palmRejectedFingerTouches.contains(key) {
                    if isTerminal { palmRejectedFingerTouches.remove(key) }
                    activeFingerMap.removeValue(forKey: key)
                    continue
                }
                let pid: UInt32
                if let existing = activeFingerMap[key] {
                    pid = existing
                } else {
                    if palmActive && !isTerminal {
                        // Reject this touch for its entire lifetime; don't turn a later
                        // move into a synthetic down after the pencil grace window.
                        palmRejectedFingerTouches.insert(key)
                        continue
                    }
                    pid = nextFingerId
                    nextFingerId = (nextFingerId % 64) + 1
                    activeFingerMap[key] = pid
                }
                let wasForwarded = activeFingerPoints[pid] != nil
                if (phaseState == 3 || phaseState == 4) && !wasForwarded {
                    activeFingerMap.removeValue(forKey: key)
                    continue
                }

                let pt = touch.preciseLocation(in: self)
                let norm = normalize(point: pt)
                let rad = Float(touch.majorRadius * contentScaleFactor)
                let forwardedState: UInt16 = phaseState == 2 && !wasForwarded ? 1 : phaseState
                let point = TxdrTouchPoint(
                    pointerId: pid,
                    state: forwardedState,
                    normX: norm.x,
                    normY: norm.y,
                    radiusX: rad,
                    radiusY: rad,
                    pressure: 0.5
                )
                fingerPoints.append(point)
                if phaseState == 3 || phaseState == 4 {
                    activeFingerMap.removeValue(forKey: key)
                    activeFingerPoints.removeValue(forKey: pid)
                } else {
                    activeFingerPoints[pid] = point
                }
            }
        }

        if !fingerPoints.isEmpty {
            onTouchBatch?(Array(fingerPoints.prefix(10)), false)
        }
    }

    private func normalize(point: CGPoint) -> (x: Float, y: Float) {
        let w = max(bounds.width, 1.0)
        let h = max(bounds.height, 1.0)
        let nx = Float(min(max(point.x / w, 0.0), 1.0))
        let ny = Float(min(max(point.y / h, 0.0), 1.0))
        return (nx, ny)
    }

    private func computeTiltDegrees(altitude: Float, azVec: CGVector) -> (Float, Float) {
        // altitude = pi/2 is vertical (0 deg tilt), 0 is flat (90 deg tilt)
        let tiltMag = max(0.0, min(90.0, (Float.pi * 0.5 - altitude) * 180.0 / Float.pi))
        let tx = max(-90.0, min(90.0, Float(azVec.dx) * tiltMag))
        let ty = max(-90.0, min(90.0, Float(azVec.dy) * tiltMag))
        return (tx, ty)
    }

    private func normalizedDegrees(_ deg: Float) -> Float {
        var r = deg.truncatingRemainder(dividingBy: 360.0)
        if r < 0 { r += 360.0 }
        return r
    }
}

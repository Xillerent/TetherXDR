import GameController
import UIKit

/// Keep a physical modifier held while screen buttons change (and vice versa).
struct PeripheralKeys {
    private static let allowed = VirtualKeyboardKey.supportedUsages
    private(set) var hardware: [UInt8] = []
    var overlay: [UInt8] = []
    var combined: [UInt8] {
        overlay + hardware.filter { !overlay.contains($0) }
    }

    static func accepts(_ usage: UInt8) -> Bool { allowed.contains(usage) }

    mutating func update(_ usage: UInt8, down: Bool) -> Bool {
        guard Self.allowed.contains(usage) else { return false }
        guard down != hardware.contains(usage) else { return false }
        if down { hardware.append(usage) }
        else { hardware.removeAll { $0 == usage } }
        return true
    }

    mutating func releaseHardware() { hardware.removeAll() }
}

enum CursorPresentation: UInt8 {
    case automatic = 0, windows = 1, iPad = 2
}

struct PointerPreferences: Equatable {
    var useIPadPointer = false
    var reverseWheel = false
    var sensitivity = 40.0
    static let range = 5.0...200.0
    static let sensitivityKey = "TetherXDR.peripheralSensitivity"
    static let cursorKey = "TetherXDR.peripheralIPadPointer"
    static let reverseWheelKey = "TetherXDR.peripheralReverseWheel"

    static func load(from defaults: UserDefaults = .standard) -> Self {
        var setting = Self()
        setting.useIPadPointer = defaults.bool(forKey: cursorKey)
        setting.reverseWheel = defaults.bool(forKey: reverseWheelKey)
        let saved = defaults.double(forKey: sensitivityKey)
        if range.contains(saved) { setting.sensitivity = saved }
        return setting
    }

    func save(to defaults: UserDefaults = .standard) {
        defaults.set(useIPadPointer, forKey: Self.cursorKey)
        defaults.set(reverseWheel, forKey: Self.reverseWheelKey)
        defaults.set(sensitivity, forKey: Self.sensitivityKey)
    }

    func wheelDelta(_ movement: Int16) -> Int16 {
        reverseWheel ? Int16(clamping: -Int(movement)) : movement
    }

    func presentation(active: Bool, locked: Bool) -> CursorPresentation {
        guard active else { return .automatic }
        return useIPadPointer || !locked ? .iPad : .windows
    }
}

/// Preserve fractional motion so a mouse at 5% can still move one pixel at a time.
struct MouseMotionAccumulator {
    private var x = 0.0
    private var y = 0.0

    mutating func consume(_ dx: Float, _ dy: Float, sensitivity: Double) -> TxdrMouseDelta? {
        guard dx.isFinite, dy.isFinite, PointerPreferences.range.contains(sensitivity) else { return nil }
        x += Double(dx) * sensitivity / 100
        y -= Double(dy) * sensitivity / 100
        let mx = Int16(min(32767, max(-32767, x.rounded())))
        let my = Int16(min(32767, max(-32767, y.rounded())))
        x -= x.rounded()
        y -= y.rounded()
        guard mx != 0 || my != 0 else { return nil }
        return TxdrMouseDelta(dx: mx, dy: my)
    }
}

/// UIKit reports scroll translations in points. GameController reports wheel units.
/// Some mice deliver both for the same turn. Keep the first active source until
/// it falls quiet, without throttling successive notches from that source.
struct PeripheralWheel {
    enum Source { case discrete, continuous, controller }
    private var active: Source?
    private var lastTime = -Double.infinity
    private var remainder = 0.0

    mutating func consume(_ y: Double, from source: Source, at time: TimeInterval) -> Int16? {
        guard y.isFinite, y != 0 else { return nil }
        if source != active {
            guard time - lastTime >= 0.1 else { return nil }
            active = source
            remainder = 0
        }
        lastTime = time
        let notches: Double
        switch source {
        case .discrete: notches = y > 0 ? 1 : -1
        case .continuous: notches = y / 40
        case .controller: notches = y
        }
        remainder += max(-16, min(16, notches)) * 120
        let delta = Int16(remainder)
        remainder -= Double(delta)
        return delta == 0 ? nil : delta
    }
}

@MainActor
final class MobilePeripheralInput: NSObject {
    static let preference = "TetherXDR.mobilePeripheralControl"
    var sensitivity = PointerPreferences().sensitivity
    var onButtons: ((UInt8) -> Void)?
    var onMove: ((TxdrMouseDelta) -> Void)?
    var onWheel: ((Int16) -> Void)?
    var canForward: (() -> Bool)?
    var pointerLocked: (() -> Bool)?
    private var mouse: GCMouseInput?
    private var buttons: UInt8 = 0
    private var motion = MouseMotionAccumulator()
    private var wheel = PeripheralWheel()
    private var wheelEnabled = false
    var hasMouse: Bool { mouse != nil }

    // UIKit can deliver scroll events even when GCMouse.current is nil.
    // Never let the scroll recognizers claim finger, Pencil or button drags.
    func installScrollGestures(on surface: UIView) {
        for mask: UIScrollTypeMask in [.discrete, .continuous] {
            let pan = UIPanGestureRecognizer(target: self, action: #selector(handleScroll(_:)))
            pan.allowedTouchTypes = []
            pan.allowedScrollTypesMask = mask
            pan.cancelsTouchesInView = false
            surface.addGestureRecognizer(pan)
        }
    }

    @objc private func handleScroll(_ pan: UIPanGestureRecognizer) {
        guard pan.state == .began || pan.state == .changed || pan.state == .ended else { return }
        let y = pan.translation(in: pan.view).y
        pan.setTranslation(.zero, in: pan.view)
        forwardWheel(Double(y), from: pan.allowedScrollTypesMask == .discrete ? .discrete : .continuous)
    }

    func forwardWheel(_ y: Double, from source: PeripheralWheel.Source) {
        guard wheelEnabled, canForward?() == true else { return }
        if let delta = wheel.consume(y, from: source, at: ProcessInfo.processInfo.systemUptime) {
            onWheel?(delta)
        }
    }

    // Reconcile on scene/stream changes and on the existing foreground HUD tick.
    func refresh(mouseEnabled: Bool) {
        wheelEnabled = mouseEnabled
        if !mouseEnabled { wheel = PeripheralWheel() }
        let next = mouseEnabled ? GCMouse.current?.mouseInput : nil
        if mouse !== next {
            wheel = PeripheralWheel()
            mouse?.mouseMovedHandler = nil
            mouse?.scroll.valueChangedHandler = nil
            for button in buttonList(mouse) { button?.pressedChangedHandler = nil }
            releasePointer()
            mouse = next
            guard let next else { return }
            GCMouse.current?.handlerQueue = .main
            next.mouseMovedHandler = { [weak self] input, x, y in
                guard let self, self.mouse === input, self.acceptRelative(), x.isFinite, y.isFinite else { return }
                if let movement = self.motion.consume(x, y, sensitivity: self.sensitivity) {
                    self.onMove?(movement)
                }
            }
            for (index, button) in buttonList(next).enumerated() {
                button?.pressedChangedHandler = { [weak self, weak next] _, _, down in
                    guard let self, let next, self.mouse === next, self.acceptRelative() else { return }
                    let mask = UInt8(1 << index)
                    if down { self.buttons |= mask } else { self.buttons &= ~mask }
                    self.onButtons?(self.buttons)
                }
            }
            next.scroll.valueChangedHandler = { [weak self, weak next] _, _, y in
                guard let self, let next, self.mouse === next else { return }
                self.forwardWheel(Double(y), from: .controller)
            }
        }
        if pointerLocked?() != true { releasePointer() }
    }

    private func buttonList(_ input: GCMouseInput?) -> [GCControllerButtonInput?] {
        guard let input else { return [] }
        let extra = input.auxiliaryButtons ?? []
        return [input.leftButton, input.rightButton, input.middleButton,
                extra.first, extra.dropFirst().first]
    }

    private func acceptRelative() -> Bool {
        if canForward?() == true && pointerLocked?() == true { return true }
        releasePointer()
        return false
    }

    private func releasePointer() {
        motion = MouseMotionAccumulator()
        if buttons != 0 { buttons = 0; onButtons?(0) }
    }
}

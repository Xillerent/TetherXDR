import GameController
import UIKit

/// Keep a physical modifier held while screen buttons change (and vice versa).
struct PeripheralKeys {
    private static let allowed = VirtualKeyboardKey.supportedUsages
    private(set) var hardware = Set<UInt8>()
    var overlay: [UInt8] = []
    var combined: [UInt8] {
        overlay + hardware.subtracting(overlay).sorted()
    }

    mutating func update(_ usage: UInt8, down: Bool) -> Bool {
        guard Self.allowed.contains(usage) else { return false }
        if down { return hardware.insert(usage).inserted }
        return hardware.remove(usage) != nil
    }

    mutating func releaseHardware() { hardware.removeAll() }
}

@MainActor
final class MobilePeripheralInput {
    static let preference = "TetherXDR.mobilePeripheralControl"
    var onKey: ((UInt8, Bool) -> Void)?
    var onKeyboardRelease: (() -> Void)?
    var onButtons: ((UInt8) -> Void)?
    var onMove: ((TxdrMouseDelta) -> Void)?
    var onWheel: ((Int16) -> Void)?
    var canForward: (() -> Bool)?
    var pointerLocked: (() -> Bool)?
    private var keyboard: GCKeyboardInput?
    private var mouse: GCMouseInput?
    private var buttons: UInt8 = 0
    private var remainder = CGPoint.zero
    private var wheel: Float = 0
    var hasMouse: Bool { mouse != nil }

    // Reconcile on scene/stream changes and on the existing foreground HUD tick.
    func refresh(keyboardEnabled: Bool, mouseEnabled: Bool) {
        let keys = keyboardEnabled ? GCKeyboard.coalesced?.keyboardInput : nil
        if keyboard !== keys {
            keyboard?.keyChangedHandler = nil
            onKeyboardRelease?()
            keyboard = keys
            GCKeyboard.coalesced?.handlerQueue = .main
            keys?.keyChangedHandler = { [weak self] input, _, key, down in
                guard let self, self.keyboard === input, let usage = UInt8(exactly: key.rawValue) else { return }
                guard self.canForward?() == true else { self.onKeyboardRelease?(); return }
                self.onKey?(usage, down)
            }
        }

        let next = mouseEnabled ? GCMouse.current?.mouseInput : nil
        if mouse !== next {
            mouse?.mouseMovedHandler = nil
            mouse?.scroll.valueChangedHandler = nil
            for button in buttonList(mouse) { button?.pressedChangedHandler = nil }
            releasePointer()
            mouse = next
            guard let next else { return }
            GCMouse.current?.handlerQueue = .main
            next.mouseMovedHandler = { [weak self] input, x, y in
                guard let self, self.mouse === input, self.acceptRelative(), x.isFinite, y.isFinite else { return }
                self.remainder.x += CGFloat(x)
                self.remainder.y -= CGFloat(y)
                let dx = Int16(clamping: Int(self.remainder.x))
                let dy = Int16(clamping: Int(self.remainder.y))
                self.remainder.x -= CGFloat(dx)
                self.remainder.y -= CGFloat(dy)
                if dx != 0 || dy != 0 { self.onMove?(TxdrMouseDelta(dx: dx, dy: dy)) }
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
                guard let self, let next, self.mouse === next, self.canForward?() == true, y.isFinite else { return }
                self.wheel += max(-16, min(16, y)) * 120
                let delta = Int16(self.wheel)
                self.wheel -= Float(delta)
                if delta != 0 { self.onWheel?(delta) }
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
        remainder = .zero
        wheel = 0
        if buttons != 0 { buttons = 0; onButtons?(0) }
    }
}

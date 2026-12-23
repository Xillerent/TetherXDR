import SwiftUI
import UIKit
import XCTest
@testable import TetherXDR

@MainActor
final class GameControlsRenderingTests: XCTestCase {
    func testGameTouchWithClicksOffIgnoresTapsAndOnlySendsRelativeDrag() {
        let surface = DisplayMetalTouchView(frame: CGRect(x: 0, y: 0, width: 800, height: 600))
        surface.setInputCaptureEnabled(true)
        surface.setMouseInputEnabled(true)
        surface.gameMappingTouchEnabled = true
        surface.gameRelativeMouseEnabled = true
        let finger = NSObject()
        let otherFinger = NSObject()
        let owner = ObjectIdentifier(finger)
        var mouse: [TxdrMouseEvent] = []
        var deltas: [TxdrMouseDelta] = []
        surface.onMouseEvent = { mouse.append($0) }
        surface.onMouseRelative = { deltas.append($0) }

        for tap in [CGPoint(x: 100, y: 500), CGPoint(x: 700, y: 50)] {
            surface.handleGameTouch(owner, at: tap, phase: 1)
            surface.handleGameTouch(owner, at: CGPoint(x: tap.x + 2, y: tap.y + 2), phase: 3)
        }
        XCTAssertTrue(mouse.isEmpty)
        XCTAssertTrue(deltas.isEmpty)

        surface.handleGameTouch(owner, at: CGPoint(x: 500, y: 350), phase: 1)
        surface.handleGameTouch(ObjectIdentifier(otherFinger), at: .zero, phase: 1)
        surface.handleGameTouch(ObjectIdentifier(otherFinger), at: CGPoint(x: 700, y: 50), phase: 2)
        surface.handleGameTouch(owner, at: CGPoint(x: 503, y: 350), phase: 2)
        XCTAssertTrue(deltas.isEmpty)
        surface.handleGameTouch(owner, at: CGPoint(x: 514, y: 350), phase: 2)
        surface.handleGameTouch(owner, at: CGPoint(x: 518, y: 332), phase: 2)
        surface.handleGameTouch(owner, at: CGPoint(x: 518, y: 332), phase: 3)
        XCTAssertEqual(deltas, [TxdrMouseDelta(dx: 14, dy: 0), TxdrMouseDelta(dx: 4, dy: -18)])
        XCTAssertTrue(mouse.isEmpty)
    }

    func testGameTouchWithClicksOnClicksOnlyOnTapRelease() {
        let surface = DisplayMetalTouchView(frame: CGRect(x: 0, y: 0, width: 800, height: 600))
        surface.setInputCaptureEnabled(true)
        surface.setMouseInputEnabled(true)
        surface.gameMappingTouchEnabled = true
        surface.gameRelativeMouseEnabled = true
        surface.gameTouchClickEnabled = true
        let finger = NSObject()
        let owner = ObjectIdentifier(finger)
        var mouse: [TxdrMouseEvent] = []
        var deltas: [TxdrMouseDelta] = []
        surface.onMouseEvent = { mouse.append($0) }
        surface.onMouseRelative = { deltas.append($0) }

        let tap = CGPoint(x: 200, y: 300)
        surface.handleGameTouch(owner, at: tap, phase: 1)
        XCTAssertTrue(mouse.isEmpty)
        surface.handleGameTouch(owner, at: tap, phase: 3)
        XCTAssertEqual(mouse.map(\.buttons), [1, 0])
        XCTAssertEqual(mouse.first?.x, 0.25)
        XCTAssertTrue(mouse.last?.x.isNaN == true)
        XCTAssertTrue(deltas.isEmpty)
        mouse.removeAll()

        surface.handleGameTouch(owner, at: tap, phase: 1)
        surface.handleGameTouch(owner, at: CGPoint(x: 200, y: 330), phase: 3)
        XCTAssertEqual(deltas, [TxdrMouseDelta(dx: 0, dy: 30)])
        surface.handleGameTouch(owner, at: tap, phase: 1)
        surface.handleGameTouch(owner, at: CGPoint(x: 770, y: 565), phase: 4)
        XCTAssertEqual(deltas.count, 1)
        XCTAssertTrue(mouse.isEmpty)
    }

    func testGameSwipeSensitivityPreservesFractionalMovement() {
        let key = GameSwipeSensitivity.storageKey
        let defaults = UserDefaults.standard
        let previous = defaults.object(forKey: key)
        defer {
            if let previous { defaults.set(previous, forKey: key) }
            else { defaults.removeObject(forKey: key) }
        }
        defaults.removeObject(forKey: key)
        XCTAssertEqual(GameSwipeSensitivity.load(), 100)
        defaults.set(401, forKey: key)
        XCTAssertEqual(GameSwipeSensitivity.load(), 400)
        defaults.set(24, forKey: key)
        XCTAssertEqual(GameSwipeSensitivity.load(), 25)
        defaults.set(150, forKey: key)

        let surface = DisplayMetalTouchView(frame: CGRect(x: 0, y: 0, width: 800, height: 600))
        surface.setInputCaptureEnabled(true)
        surface.setMouseInputEnabled(true)
        surface.gameMappingTouchEnabled = true
        surface.gameRelativeMouseEnabled = true
        let finger = NSObject()
        let owner = ObjectIdentifier(finger)
        var deltas: [TxdrMouseDelta] = []
        surface.onMouseRelative = { deltas.append($0) }
        surface.handleGameTouch(owner, at: CGPoint(x: 200, y: 200), phase: 1)
        surface.handleGameTouch(owner, at: CGPoint(x: 212, y: 200), phase: 2)
        surface.handleGameTouch(owner, at: CGPoint(x: 213, y: 200), phase: 2)
        surface.handleGameTouch(owner, at: CGPoint(x: 214, y: 200), phase: 3)
        XCTAssertEqual(deltas.map(\.dx), [18, 2, 1])
    }

    func testMouseModeMovesRelativelyAndTapsAtExistingPointer() {
        let surface = DisplayMetalTouchView(frame: CGRect(x: 0, y: 0, width: 800, height: 600))
        surface.setInputCaptureEnabled(true)
        surface.setMouseInputEnabled(true)
        surface.mouseTrackpadEnabled = true
        let finger = NSObject()
        let owner = ObjectIdentifier(finger)
        var mouse: [TxdrMouseEvent] = []
        var deltas: [TxdrMouseDelta] = []
        surface.onMouseEvent = { mouse.append($0) }
        surface.onMouseRelative = { deltas.append($0) }
        let origin = CGPoint(x: 700, y: 440)
        surface.handleGameTouch(owner, at: origin, phase: 1)
        surface.handleGameTouch(owner, at: origin, phase: 3)
        XCTAssertEqual(mouse.map(\.buttons), [1, 0])
        XCTAssertTrue(mouse.allSatisfy { $0.x.isNaN && $0.y.isNaN })
        mouse.removeAll()

        surface.handleGameTouch(owner, at: origin, phase: 1)
        surface.handleGameTouch(owner, at: CGPoint(x: 708, y: 430), phase: 2)
        surface.handleGameTouch(owner, at: CGPoint(x: 708, y: 430), phase: 3)
        XCTAssertEqual(deltas, [TxdrMouseDelta(dx: 8, dy: -10)])
        XCTAssertTrue(mouse.isEmpty)

        deltas.removeAll()
        surface.mouseTrackpadSensitivity = 175
        surface.handleGameTouch(owner, at: origin, phase: 1)
        surface.mouseTrackpadSensitivity = 25
        surface.handleGameTouch(owner, at: CGPoint(x: 708, y: 424), phase: 3)
        XCTAssertEqual(deltas, [TxdrMouseDelta(dx: 14, dy: -28)])
    }

    func testMouseModePanelButtonsWheelAndSavedLayout() throws {
        let scene = try XCTUnwrap(UIApplication.shared.connectedScenes.compactMap { $0 as? UIWindowScene }
            .first { $0.activationState == .foregroundActive })
        let previousWindow = scene.windows.first { $0.isKeyWindow }
        let window = UIWindow(windowScene: scene)
        window.overrideUserInterfaceStyle = .dark
        defer {
            window.isHidden = true
            window.rootViewController = nil
            previousWindow?.makeKey()
        }
        let controller = UIViewController()
        controller.view.backgroundColor = .systemBackground
        let panel = MouseModeOverlay(frame: controller.view.bounds)
        panel.isHidden = false
        panel.autoresizingMask = [.flexibleWidth, .flexibleHeight]
        panel.applyAppearance(transparency: 0.55, liveMaterial: false)
        controller.view.addSubview(panel)
        window.rootViewController = controller
        window.makeKeyAndVisible()
        window.layoutIfNeeded()
        panel.resetButtonPositions()
        defer { panel.resetButtonPositions() }

        let identifiers = ["mouseModeButton.left", "mouseModeButton.right", "mouseModeButton.middle"]
        let buttons = try identifiers.map { id in
            try XCTUnwrap(panel.subviews.first { $0.accessibilityIdentifier == id } as? UIButton)
        }
        XCTAssertEqual(buttons.map(\.accessibilityLabel), ["鼠标左键", "鼠标右键", "鼠标中键"])
        var masks: [UInt8] = []
        panel.onButtonsChanged = { masks.append($0) }
        for button in buttons {
            button.sendActions(for: .touchDown)
            button.sendActions(for: .touchUpInside)
        }
        XCTAssertEqual(masks, [1, 0, 2, 0, 4, 0])
        var scrolling: [Int16] = []
        panel.onWheel = { scrolling.append($0) }
        let slider = try XCTUnwrap(panel.subviews.first { $0.accessibilityIdentifier == "mouseModeWheel" } as? UIControl)
        slider.accessibilityIncrement()
        slider.accessibilityDecrement()
        XCTAssertEqual(scrolling, [120, -120])

        let initial = buttons.map(\.frame)
        let initialWheel = slider.frame
        XCTAssertNil(panel.hitTest(CGPoint(x: 20, y: panel.bounds.midY), with: nil))
        panel.setEditing(true)
        panel.moveButton(at: 0, by: CGPoint(x: -150, y: -60))
        panel.moveButton(at: 2, by: CGPoint(x: -260, y: 80))
        panel.layoutIfNeeded()
        XCTAssertNotEqual(buttons[0].frame, initial[0])
        XCTAssertEqual(buttons[1].frame, initial[1])
        XCTAssertNotEqual(buttons[2].frame, initial[2])
        XCTAssertEqual(slider.frame, initialWheel)
        let moved = buttons.map(\.frame)
        panel.moveButton(at: 1, by: CGPoint(x: -100, y: 45))
        XCTAssertEqual(buttons[0].frame, moved[0])
        XCTAssertNotEqual(buttons[1].frame, moved[1])
        XCTAssertEqual(buttons[2].frame, moved[2])
        buttons[0].sendActions(for: .touchDown)
        slider.accessibilityIncrement()
        XCTAssertEqual(masks, [1, 0, 2, 0, 4, 0])
        XCTAssertEqual(scrolling, [120, -120])

        let restored = MouseModeOverlay(frame: panel.frame)
        restored.isHidden = false
        controller.view.addSubview(restored)
        restored.layoutIfNeeded()
        let restoredFrames = try identifiers.map { id in
            try XCTUnwrap(restored.subviews.first { $0.accessibilityIdentifier == id }?.frame)
        }
        XCTAssertEqual(restoredFrames, buttons.map(\.frame))
        restored.removeFromSuperview()
        try saveScreenshot(window, file: "MouseMode.png")
        panel.resetButtonPositions()
        XCTAssertEqual(buttons.map(\.frame), initial)

        let suite = "MouseModeSettingsTests.\(UUID())"
        let defaults = try XCTUnwrap(UserDefaults(suiteName: suite))
        defer { defaults.removePersistentDomain(forName: suite) }
        defaults.set(true, forKey: "TetherXDR.mouseModeEnabled")
        var settings = MouseModeSettings.load(from: defaults)
        XCTAssertTrue(settings.isEnabled)
        settings[.left] = 1.5
        settings[.right] = 0.8
        settings.sensitivity = 175
        settings.buttonOpacity = 0.42
        settings.save(to: defaults)
        let saved = MouseModeSettings.load(from: defaults)
        XCTAssertEqual(saved, settings)
        panel.applySettings(saved)
        panel.layoutIfNeeded()
        XCTAssertEqual(buttons[0].bounds.width, initial[0].width * 1.5, accuracy: 0.01)
        XCTAssertEqual(buttons[1].bounds.width, initial[1].width * 0.8, accuracy: 0.01)
        XCTAssertEqual(buttons[2].bounds.width, initial[2].width, accuracy: 0.01)
        XCTAssertEqual(buttons[0].alpha, 0.42, accuracy: 0.01)
        XCTAssertTrue(panel.hitTest(CGPoint(x: buttons[0].frame.midX, y: buttons[0].frame.midY), with: nil) === buttons[0])
    }

    func testMappingSettingsAndTouchClickRendering() throws {
        let scene = try XCTUnwrap(UIApplication.shared.connectedScenes.compactMap { $0 as? UIWindowScene }
            .first { $0.activationState == .foregroundActive })
        let previousWindow = scene.windows.first { $0.isKeyWindow }
        let window = UIWindow(windowScene: scene)
        window.overrideUserInterfaceStyle = .dark
        defer {
            window.isHidden = true
            window.rootViewController = nil
            previousWindow?.makeKey()
        }
        let profiles = GameMappingProfiles.load()
        var mouseMode = MouseModeSettings()
        mouseMode.isEnabled = true
        let settings = XDRSettingsView(chinese: true, keyboardNeedsHostUpdate: false, mouseNeedsHostUpdate: false,
            mouseModeNeedsHostUpdate: false, canArrangeMouseButtons: true,
            canResetPencil: true, canResetMouse: true,
            values: .init(appearance: .dark, pencilCursor: .load(), followsSystemGlass: true, glassTransparency: 0.5,
                          hudVisible: true, hudMetrics: .load(), oledProtectEnabled: false, lowLatencyPCMAudio: false,
                          lightweightStreamOverlays: true, inputCaptureEnabled: true, peripheralControl: true, palmRejectionEnabled: true,
                          zbrushMaskEnabled: false, zBrushPressurePercent: 100, customGestureBindings: .load(),
                          virtualKeyboardLayout: .defaults, gameControlsEnabled: true, gameTouchClickEnabled: true,
                          gameProfiles: profiles, mouseMode: mouseMode, wiredPortSettings: .load()),
            onChange: { _ in }, onAction: { _ in })
        window.rootViewController = UIHostingController(rootView: NavigationStack {
            Form { settings.mappingSettings }.navigationTitle("设置")
        })
        window.makeKeyAndVisible()
        try saveScreenshot(window, file: "MappingSettings.png")
        window.rootViewController = UIHostingController(rootView: NavigationStack {
            Form {
                Section("有线连接") {
                    WiredBitrateSettingsView(mbps: .constant(5000), chinese: true)
                }
            }.navigationTitle("设置")
        })
        try saveScreenshot(window, file: "WiredBitrate.png")
        window.rootViewController = UIHostingController(rootView: NavigationStack {
            Form { settings.inputSection }.navigationTitle("设置")
        })
        try saveScreenshot(window, file: "MobilePeripherals.png")

        let pickerState = DisplayTargetPickerState()
        pickerState.targets = [TxdrDisplayTarget(id: "monitor-1", name: "X30", width: 1920, height: 1080,
                                               scale: 100, refreshRate: 120, isPrimary: true, isHDR: false)]
        var displayReply = Data(repeating: 0, count: 36)
        displayReply.replaceSubrange(4..<13, with: "monitor-1".utf8)
        for value in [UInt16(1920), 1080, 1920, 1080, 100] {
            displayReply.append(UInt8(truncatingIfNeeded: value))
            displayReply.append(UInt8(truncatingIfNeeded: value >> 8))
        }
        displayReply.append(0)
        pickerState.active = try XCTUnwrap(TxdrDisplayTargetStatus(data: displayReply))
        pickerState.currentHost = "test"
        pickerState.canSaveDefault = true
        pickerState.defaultID = "X30"
        pickerState.savedDefaults = ["test": "X30"]
        window.rootViewController = UIHostingController(rootView: DisplayTargetPicker(
            state: pickerState, chinese: true, onDefault: { _ in }, onRemoveDefault: { _ in },
            onRefresh: {}, onSelect: { _ in }, onReconnect: {}, onClose: {}))
        try saveScreenshot(window, file: "StartupDisplay.png")

        window.rootViewController = UIHostingController(rootView: NavigationStack {
            GameMappingSettingsView(profiles: .constant(profiles), isEnabled: .constant(true),
                                    touchClickEnabled: .constant(true), chinese: true,
                                    mouseNeedsHostUpdate: false, arrange: {})
        })
        try saveScreenshot(window, file: "GameMappingSettings.png")
        window.rootViewController = UIHostingController(rootView: NavigationStack { settings.mouseModeCustomization })
        try saveScreenshot(window, file: "MouseModeSettings.png")
        window.rootViewController = UIHostingController(rootView: NavigationStack {
            Form { settings.mouseModeSection }.navigationTitle("鼠标模式")
        })
        try saveScreenshot(window, file: "ResetMouse.png")
        window.rootViewController = UIHostingController(rootView: NavigationStack { USBFilesSettingsView(chinese: true) })
        try saveScreenshot(window, file: "USBFiles.png")
    }

    func testProtectedDesktopShowsLocalActionCard() throws {
        let scene = try XCTUnwrap(UIApplication.shared.connectedScenes.compactMap { $0 as? UIWindowScene }
            .first { $0.activationState == .foregroundActive })
        let previousWindow = scene.windows.first { $0.isKeyWindow }
        let window = UIWindow(windowScene: scene)
        let controller = DisplayViewController()
        window.rootViewController = controller
        window.makeKeyAndVisible()
        defer {
            window.isHidden = true
            window.rootViewController = nil
            previousWindow?.makeKey()
        }
        window.layoutIfNeeded()
        let label = try XCTUnwrap(Mirror(reflecting: controller).children
            .first { $0.label == "idleTitleLabel" }?.value as? UILabel)
        let initial = label.text
        controller.updateDesktopCaptureState(.paused)
        XCTAssertTrue(["Windows 需要本机操作", "Action Needed on Windows"].contains(label.text ?? ""))
        try saveScreenshot(window, file: "ProtectedDesktop.png")
        controller.updateDesktopCaptureState(.restored)
        XCTAssertEqual(label.text, initial)
    }

    private func saveScreenshot(_ window: UIWindow, file: String) throws {
        window.layoutIfNeeded()
        let scene = try XCTUnwrap(window.windowScene)
        let format = UIGraphicsImageRendererFormat()
        format.scale = scene.screen.scale
        let screenshot = UIGraphicsImageRenderer(bounds: window.bounds, format: format).image { _ in
            window.drawHierarchy(in: window.bounds, afterScreenUpdates: true)
        }
        let documents = try XCTUnwrap(FileManager.default.urls(for: .documentDirectory, in: .userDomainMask).first)
        try XCTUnwrap(screenshot.pngData()).write(to: documents.appendingPathComponent(file), options: .atomic)
    }

    func testGameControlsDragAndJoystickInDisplayController() throws {
        let scene = try XCTUnwrap(UIApplication.shared.connectedScenes.compactMap { $0 as? UIWindowScene }
            .first { $0.activationState == .foregroundActive })
        let previousWindow = scene.windows.first { $0.isKeyWindow }
        let window = UIWindow(windowScene: scene)
        let controller = DisplayViewController()
        window.rootViewController = controller
        window.makeKeyAndVisible()
        defer {
            window.isHidden = true
            window.rootViewController = nil
            previousWindow?.makeKey()
        }
        window.layoutIfNeeded()

        let overlay = try XCTUnwrap(controller.view.subviews.compactMap { $0 as? GameControlsOverlay }.first)
        let idleCard = try XCTUnwrap(Mirror(reflecting: controller).children
            .first { $0.label == "idleCard" }?.value as? UIView)
        idleCard.isHidden = true
        var layout = GameMappingLayout.defaults
        layout.movementUsages[0] = 0
        layout.movementUsages[2] = 0
        layout.addButton(kind: .mouse(5), label: "X2")
        overlay.apply(layout: layout, chinese: true)
        overlay.isHidden = false
        overlay.superview?.bringSubviewToFront(overlay)
        overlay.layoutIfNeeded()
        XCTAssertEqual(overlay.subviews.count, layout.controls.count)
        XCTAssertGreaterThan(overlay.bounds.width, 300)
        XCTAssertGreaterThan(overlay.bounds.height, 300)
        let stick = try XCTUnwrap(overlay.subviews.first { $0.accessibilityLabel == "移动摇杆" })
        let added = try XCTUnwrap(overlay.subviews.first { $0.accessibilityLabel == "X2" })
        XCTAssertTrue(added.layer.masksToBounds)
        let action = overlay.subviews[1]
        let stickStart = stick.frame
        let addedStart = added.frame
        let actionStart = action.frame
        let actionID = layout.controls[1].id
        let addedID = try XCTUnwrap(layout.controls.last?.id)
        let actionOwner = ObjectIdentifier(action)
        let addedOwner = ObjectIdentifier(added)
        var saved: [GameMappingLayout] = []
        overlay.onLayoutChanged = { saved.append($0) }
        overlay.setEditing(true)
        XCTAssertFalse(stick.point(inside: CGPoint(x: stick.bounds.midX, y: stick.bounds.midY), with: nil))

        let actionPickup = CGPoint(x: actionStart.midX, y: actionStart.midY)
        let addedPickup = CGPoint(x: addedStart.midX, y: addedStart.midY)
        overlay.handle(actionID, phase: .began, point: actionPickup, owner: actionOwner)
        overlay.handle(addedID, phase: .began, point: addedPickup, owner: addedOwner)
        for distance in stride(from: 10.0, through: 80.0, by: 10.0) {
            overlay.handle(actionID, phase: .moved,
                           point: CGPoint(x: actionPickup.x - distance, y: actionPickup.y), owner: actionOwner)
            overlay.setNeedsLayout()
            overlay.layoutIfNeeded()
            XCTAssertEqual(action.frame.minX, actionStart.minX - distance, accuracy: 0.01)
        }
        let moved = CGPoint(x: addedPickup.x, y: addedPickup.y - 70)
        overlay.handle(addedID, phase: .moved, point: moved, owner: addedOwner)
        XCTAssertEqual(added.frame.minY, addedStart.minY - 70, accuracy: 0.01)
        XCTAssertTrue(saved.isEmpty)
        overlay.handle(actionID, phase: .ended,
                       point: CGPoint(x: actionPickup.x - 80, y: actionPickup.y), owner: actionOwner)
        XCTAssertEqual(saved.count, 1)
        XCTAssertEqual(saved.first?.controls.last, layout.controls.last)
        overlay.handle(addedID, phase: .cancelled, point: moved, owner: addedOwner)
        overlay.layoutIfNeeded()
        XCTAssertEqual(added.frame, addedStart)
        XCTAssertEqual(stick.frame, stickStart)

        overlay.setEditing(false)
        overlay.setInputEnabled(true)
        var sent: [[UInt8]] = []
        overlay.onKeysChanged = { sent.append($0) }
        let owner = ObjectIdentifier(stick)
        let up = CGPoint(x: stick.frame.midX, y: stick.frame.midY - stick.bounds.height * 0.4)
        let right = CGPoint(x: stick.frame.midX + stick.bounds.width * 0.4, y: stick.frame.midY)
        overlay.handle("move", phase: .began, point: up, owner: owner)
        XCTAssertTrue(sent.isEmpty)
        overlay.handle("move", phase: .moved, point: right, owner: owner)
        XCTAssertEqual(sent, [[0x07]])

        let format = UIGraphicsImageRendererFormat()
        format.scale = scene.screen.scale
        let screenshot = UIGraphicsImageRenderer(bounds: window.bounds, format: format).image { _ in
            window.drawHierarchy(in: window.bounds, afterScreenUpdates: true)
        }
        let documents = try XCTUnwrap(FileManager.default.urls(for: .documentDirectory, in: .userDomainMask).first)
        try XCTUnwrap(screenshot.pngData()).write(to: documents.appendingPathComponent("GameControls.png"), options: .atomic)
        overlay.handle("move", phase: .ended, point: right, owner: owner)
        XCTAssertEqual(sent, [[0x07], []])
    }
}

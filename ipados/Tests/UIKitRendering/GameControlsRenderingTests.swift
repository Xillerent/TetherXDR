import SwiftUI
import UIKit
import XCTest
@testable import TetherXDR

@MainActor
final class GameControlsRenderingTests: XCTestCase {
    func testGameTouchMovementChangesTapEligibility() {
        var contact = DisplayMetalTouchView.GameTouchGesture(origin: .zero)
        contact.observe(CGPoint(x: 2, y: 2))
        XCTAssertFalse(contact.hasDragged)
        contact.observe(CGPoint(x: 12, y: 0))
        XCTAssertTrue(contact.hasDragged)
        contact.observe(.zero)
        XCTAssertTrue(contact.hasDragged)

        var releasedWithoutMove = DisplayMetalTouchView.GameTouchGesture(origin: .zero)
        releasedWithoutMove.observe(CGPoint(x: 30, y: 30))
        XCTAssertTrue(releasedWithoutMove.hasDragged)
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
        let settings = XDRSettingsView(chinese: true, keyboardNeedsHostUpdate: false, mouseNeedsHostUpdate: false,
            canResetPencil: true,
            values: .init(appearance: .dark, pencilCursor: .load(), followsSystemGlass: true, glassTransparency: 0.5,
                          hudVisible: true, hudMetrics: .load(), oledProtectEnabled: false, lowLatencyPCMAudio: false,
                          lightweightStreamOverlays: true, inputCaptureEnabled: true, palmRejectionEnabled: true,
                          zbrushMaskEnabled: false, zBrushPressurePercent: 100, customGestureBindings: .load(),
                          virtualKeyboardLayout: .defaults, gameControlsEnabled: true, gameTouchClickEnabled: true,
                          gameProfiles: profiles, wiredPortSettings: .load()),
            onChange: { _ in }, onAction: { _ in })
        window.rootViewController = UIHostingController(rootView: NavigationStack {
            Form { settings.mappingSettings }.navigationTitle("设置")
        })
        window.makeKeyAndVisible()
        try saveScreenshot(window, file: "MappingSettings.png")

        window.rootViewController = UIHostingController(rootView: NavigationStack {
            GameMappingSettingsView(profiles: .constant(profiles), isEnabled: .constant(true),
                                    touchClickEnabled: .constant(true), chinese: true,
                                    mouseNeedsHostUpdate: false, arrange: {})
        })
        try saveScreenshot(window, file: "GameMappingSettings.png")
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

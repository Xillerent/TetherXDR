import UIKit
import XCTest
@testable import TetherXDR

@MainActor
final class GameControlsRenderingTests: XCTestCase {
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

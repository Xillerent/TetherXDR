import XCTest
import UIKit
import CoreFoundation
@testable import TetherXDR

@MainActor
final class PencilCursorRenderingTests: XCTestCase {
    func testDisplayControllerPencilCursorSettingsAndRecovery() throws {
        let scene = try XCTUnwrap(
            UIApplication.shared.connectedScenes
                .compactMap { $0 as? UIWindowScene }
                .first { $0.activationState == .foregroundActive },
            "The hosted app must have an active UIWindowScene"
        )
        let window = UIWindow(windowScene: scene)
        let controller = DisplayViewController()
        window.rootViewController = controller
        window.makeKeyAndVisible()
        controller.loadViewIfNeeded()
        let root = controller.view!
        root.setNeedsLayout()
        root.layoutIfNeeded()
        window.layoutIfNeeded()

        let metal: DisplayMetalTouchView = try XCTUnwrap(child("metalTouchView", of: controller))
        let video: UIView = try XCTUnwrap(child("webRTCVideoView", of: controller))
        let cursor = metal.pencilCursorOverlay
        XCTAssertEqual(cursor.superview, root)
        XCTAssertGreaterThan(try XCTUnwrap(root.subviews.firstIndex(of: cursor)),
                             try XCTUnwrap(root.subviews.firstIndex(of: video)),
                             "The cursor overlay must render above WebRTC video")
        XCTAssertEqual(cursor.frame, metal.frame, "The cursor should cover the displayed video region")

        // Use a deterministic synthetic video background; hide unrelated idle/HUD cards.
        video.backgroundColor = UIColor(red: 0.03, green: 0.10, blue: 0.22, alpha: 1)
        video.isOpaque = true
        let idleCard: UIView = try XCTUnwrap(child("idleCard", of: controller))
        let hud: UIView = try XCTUnwrap(child("hudContainer", of: controller))
        idleCard.isHidden = true
        hud.isHidden = true
        root.layoutIfNeeded()
        video.isHidden = false
        XCTAssertFalse(video.isHidden)
        XCTAssertGreaterThan(video.bounds.width, 0)
        XCTAssertGreaterThan(video.bounds.height, 0)

        let samplePoint = CGPoint(x: video.frame.midX, y: video.frame.midY)
        let localPoint = root.convert(samplePoint, to: metal)
        metal.setInputCaptureEnabled(true)
        XCTAssertTrue(metal.updatePencilHoverCursor(state: .began, point: localPoint),
                      "A synthetic UIKit Pencil hover should be accepted")
        XCTAssertTrue(try hasBrightPixel(near: samplePoint, in: renderNativeWindow(window)),
                      "The hover ring should render over the video in the real controller hierarchy")

        var settings = PencilCursorSettings()
        settings.visibility = .contact
        cursor.settings = settings
        XCTAssertFalse(try hasBrightPixel(near: samplePoint, in: renderNativeWindow(window)),
                       "Contact-only settings should hide hover")
        cursor.update(point: localPoint, inContact: true, from: metal)
        XCTAssertTrue(try hasBrightPixel(near: samplePoint, in: renderNativeWindow(window)),
                      "Contact-only settings should show contact")

        settings.visibility = .both
        settings.outline = .custom
        settings.red = 1
        settings.green = 0
        settings.blue = 0
        cursor.settings = settings
        cursor.update(point: localPoint, inContact: false, from: metal)
        XCTAssertTrue(try hasRedPixel(near: samplePoint, in: renderNativeWindow(window)),
                      "Custom outline color should reach the displayed cursor")

        settings.isEnabled = false
        cursor.settings = settings
        XCTAssertFalse(try hasRedPixel(near: samplePoint, in: renderNativeWindow(window)))
        settings.isEnabled = true
        cursor.settings = settings

        // Mirrors Recover Pen and Touch: clear capture state, then accept a fresh hover.
        metal.setInputCaptureEnabled(false)
        XCTAssertFalse(try hasRedPixel(near: samplePoint, in: renderNativeWindow(window)),
                       "Recovery should clear the old cursor sample")
        metal.setInputCaptureEnabled(true)
        XCTAssertTrue(metal.updatePencilHoverCursor(state: .changed, point: localPoint),
                      "The first new hover after recovery should be accepted")
        let evidence = renderNativeWindow(window)
        XCTAssertTrue(try hasRedPixel(near: samplePoint, in: evidence),
                      "The custom cursor should return above video after recovery")

        let documents = try XCTUnwrap(FileManager.default.urls(for: .documentDirectory, in: .userDomainMask).first)
        let evidenceURL = documents.appendingPathComponent("Build49-Pencil.png")
        try XCTUnwrap(evidence.pngData()).write(to: evidenceURL, options: .atomic)
        let attachment = XCTAttachment(contentsOfFile: evidenceURL)
        attachment.name = "Build49 DisplayViewController Pencil cursor after recovery"
        attachment.lifetime = .keepAlways
        add(attachment)

        window.isHidden = true
        window.rootViewController = nil
    }

    private func child<T>(_ name: String, of object: Any) -> T? {
        Mirror(reflecting: object).children.first { $0.label == name }?.value as? T
    }

    private func renderNativeWindow(_ window: UIWindow) -> UIImage {
        let format = UIGraphicsImageRendererFormat()
        format.preferredRange = .standard
        format.scale = window.screen.scale
        format.opaque = true
        return UIGraphicsImageRenderer(bounds: window.bounds, format: format).image { _ in
            window.drawHierarchy(in: window.bounds, afterScreenUpdates: true)
        }
    }

    private func hasBrightPixel(near point: CGPoint, in image: UIImage) throws -> Bool {
        try neighborhood(point, in: image).contains { max($0.0, $0.1, $0.2) > 180 }
    }

    private func hasRedPixel(near point: CGPoint, in image: UIImage) throws -> Bool {
        try neighborhood(point, in: image).contains {
            ($0.0 > 180 && $0.1 < 90 && $0.2 < 90) || ($0.2 > 180 && $0.1 < 90 && $0.0 < 90)
        }
    }

    private func neighborhood(_ point: CGPoint, in image: UIImage) throws -> [(UInt8, UInt8, UInt8)] {
        let cgImage = try XCTUnwrap(image.cgImage, "Window render must provide a bitmap")
        let data = try XCTUnwrap(cgImage.dataProvider?.data, "Window bitmap must provide pixel data")
        let bytes = try XCTUnwrap(CFDataGetBytePtr(data), "Window bitmap bytes must be readable")
        let radius = Int((8 * image.scale).rounded())
        let centerX = Int(point.x * image.scale)
        let centerY = Int(point.y * image.scale)
        let width = cgImage.width
        let height = cgImage.height
        let rowBytes = cgImage.bytesPerRow
        let pixelBytes = cgImage.bitsPerPixel / 8
        return (-radius...radius).flatMap { dy in
            (-radius...radius).compactMap { dx -> (UInt8, UInt8, UInt8)? in
                let x = centerX + dx
                let y = centerY + dy
                guard x >= 0, x < width, y >= 0, y < height else { return nil }
                let offset = y * rowBytes + x * pixelBytes
                return (bytes[offset], bytes[offset + 1], bytes[offset + 2])
            }
        }
    }
}

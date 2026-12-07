import UIKit
import XCTest
import ImageIO
import CoreFoundation
@testable import TetherXDR

@MainActor
final class HostCursorRenderingTests: XCTestCase {
    func testPortraitGeometryAndClockwiseVideoRotation() throws {
        let overlay = HostCursorOverlayView(frame: CGRect(x: 0, y: 0, width: 300, height: 300))
        overlay.setVideoGeometry(size: CGSize(width: 100, height: 200), rotation: 0)
        overlay.setVideoVisible(true)
        overlay.setCursor(try XCTUnwrap(cursor(x: 0.25, y: 0.75, shape: 1)))
        let layer = try glyph(in: overlay)
        XCTAssertEqual(layer.frame.minX + 1, 112.5, accuracy: 0.01)
        XCTAssertEqual(layer.frame.minY + 1, 225, accuracy: 0.01)

        overlay.setVideoGeometry(size: CGSize(width: 100, height: 200), rotation: 90)
        XCTAssertEqual(layer.frame.minX + 1, 75, accuracy: 0.01)
        XCTAssertEqual(layer.frame.minY + 1, 112.5, accuracy: 0.01)
    }

    func testShapeZeroNilAndInvalidCoordinatesClearCursor() throws {
        let overlay = HostCursorOverlayView(frame: CGRect(x: 0, y: 0, width: 300, height: 200))
        overlay.setVideoGeometry(size: CGSize(width: 300, height: 200), rotation: 0)
        overlay.setVideoVisible(true)
        overlay.setCursor(try XCTUnwrap(cursor(x: 0.5, y: 0.5, shape: 2)))
        let layer = try glyph(in: overlay)
        let contrastLayer = try XCTUnwrap(overlay.layer.sublayers?.compactMap { $0 as? CAShapeLayer }.dropFirst().first)
        XCTAssertFalse(layer.isHidden)
        XCTAssertFalse(contrastLayer.isHidden, "Open text cursor strokes retain a white center on dark backgrounds")

        overlay.setCursor(try XCTUnwrap(cursor(x: 0.5, y: 0.5, shape: 0)))
        XCTAssertTrue(layer.isHidden)
        XCTAssertNil(layer.path)
        XCTAssertTrue(contrastLayer.isHidden)
        XCTAssertNil(contrastLayer.path)

        overlay.setCursor(try XCTUnwrap(cursor(x: 0.5, y: 0.5, shape: 1)))
        XCTAssertFalse(layer.isHidden)
        overlay.setCursor(nil)
        XCTAssertTrue(layer.isHidden)
        XCTAssertNil(layer.path)

        XCTAssertNil(cursor(x: -0.01, y: 0.5, shape: 1))
        XCTAssertNil(cursor(x: 0.5, y: 1.01, shape: 1))
        XCTAssertNil(cursor(x: .nan, y: 0.5, shape: 1))
        XCTAssertNil(cursor(x: 0.5, y: 0.5, shape: 11))
    }

    func testRepeatedMovesReuseShapeAndLeaveNoStaleCursorLayer() throws {
        let overlay = HostCursorOverlayView(frame: CGRect(x: 0, y: 0, width: 300, height: 200))
        overlay.setVideoGeometry(size: CGSize(width: 300, height: 200), rotation: 0)
        overlay.setVideoVisible(true)
        overlay.setCursor(try XCTUnwrap(cursor(x: 0.1, y: 0.2, shape: 1)))
        let layer = try glyph(in: overlay)
        let originalPath = try XCTUnwrap(layer.path)

        for index in 1...100 {
            let x = Float(index) / 101
            let y = Float(101 - index) / 101
            overlay.setCursor(try packet(at: desktopPoint, shape: 1))
            XCTAssertTrue(layer.path === originalPath, "Position-only updates should reuse the cached glyph path")
            XCTAssertFalse(layer.isHidden)
        }

        XCTAssertEqual(layer.frame.minX + 1, 300 * (100.0 / 101.0), accuracy: 0.01)
        XCTAssertEqual(layer.frame.minY + 1, 200 * (1.0 / 101.0), accuracy: 0.01)
        XCTAssertTrue(layer.animationKeys()?.isEmpty ?? true, "Cursor movement should not leave an attached animation")
        overlay.setCursor(nil)
        XCTAssertTrue(layer.isHidden)
        XCTAssertNil(layer.path, "Clearing must remove the last rendered shape")
    }

    func testArrowHandArrowHotspotsAndFullWindowEvidence() throws {
        let scene = try XCTUnwrap(
            UIApplication.shared.connectedScenes.compactMap { $0 as? UIWindowScene }
                .first { $0.activationState == .foregroundActive },
            "The hosted app must have an active UIWindowScene"
        )
        let window = UIWindow(windowScene: scene)
        defer {
            window.isHidden = true
            window.rootViewController = nil
        }
        let root = UIViewController()
        window.rootViewController = root
        window.makeKeyAndVisible()
        root.loadViewIfNeeded()
        root.view.frame = window.bounds
        root.view.backgroundColor = UIColor(white: 0.13, alpha: 1)

        // A controlled desktop and ordinary web-style button, rendered in the app's real window.
        let desktop = UIView(frame: root.view.bounds.insetBy(dx: 32, dy: 72))
        desktop.backgroundColor = UIColor(red: 0.20, green: 0.27, blue: 0.34, alpha: 1)
        desktop.layer.cornerRadius = 12
        root.view.addSubview(desktop)
        let button = UIButton(type: .system)
        button.frame = CGRect(x: desktop.bounds.midX - 80, y: desktop.bounds.midY - 24,
                              width: 160, height: 48)
        button.setTitle("Open web link", for: .normal)
        button.backgroundColor = .white
        button.layer.cornerRadius = 8
        desktop.addSubview(button)

        let overlay = HostCursorOverlayView(frame: root.view.bounds)
        root.view.addSubview(overlay)
        root.view.setNeedsLayout()
        root.view.layoutIfNeeded()
        overlay.setVideoGeometry(size: CGSize(width: overlay.bounds.width, height: overlay.bounds.height), rotation: 0)
        overlay.setVideoVisible(true)

        let layer = try glyph(in: overlay)
        let highlight = try XCTUnwrap(overlay.layer.sublayers?.compactMap { $0 as? CAShapeLayer }.dropFirst().first)
        let buttonPoint = root.view.convert(button.center, from: desktop)
        let desktopPoint = CGPoint(x: buttonPoint.x + 124, y: buttonPoint.y + 60)
        func packet(at point: CGPoint, shape: UInt8) throws -> TxdrHostCursor {
            try XCTUnwrap(cursor(x: Float(point.x / overlay.bounds.width),
                                 y: Float(point.y / overlay.bounds.height), shape: shape))
        }

        overlay.setCursor(try packet(at: desktopPoint, shape: 1))
        XCTAssertFalse(layer.isHidden)
        XCTAssertEqual(layer.bounds.size, CGSize(width: 24, height: 28))
        XCTAssertEqual(layer.position.x - 12 + 1, desktopPoint.x, accuracy: 0.01)
        XCTAssertEqual(layer.position.y - 14 + 1, desktopPoint.y, accuracy: 0.01)
        XCTAssertEqual(try XCTUnwrap(layer.path).boundingBoxOfPath.minX, 1, accuracy: 0.01)
        XCTAssertEqual(try XCTUnwrap(layer.path).boundingBoxOfPath.minY, 1, accuracy: 0.01)

        overlay.setCursor(try packet(at: buttonPoint, shape: 3))
        XCTAssertFalse(layer.isHidden)
        XCTAssertEqual(layer.bounds.size, CGSize(width: 24, height: 28))
        XCTAssertEqual(layer.position.x - 12 + 12, buttonPoint.x, accuracy: 0.01)
        XCTAssertEqual(layer.position.y - 14 + 7, buttonPoint.y, accuracy: 0.01)
        XCTAssertNil(highlight.path, "The link hand is filled and uses no contrast stroke")
        XCTAssertTrue(highlight.isHidden)
        XCTAssertEqual(try XCTUnwrap(layer.path).boundingBoxOfPath.minX, 5, accuracy: 0.01)
        XCTAssertEqual(try XCTUnwrap(layer.path).boundingBoxOfPath.minY, 6.25, accuracy: 0.01)

        // Leave the representative evidence on the larger desktop arrow.
        overlay.setCursor(try packet(at: desktopPoint, shape: 1))
        XCTAssertFalse(layer.isHidden)
        XCTAssertEqual(layer.bounds.size, CGSize(width: 24, height: 28))
        XCTAssertEqual(layer.position.x - 12 + 1, desktopPoint.x, accuracy: 0.01)
        XCTAssertEqual(layer.position.y - 14 + 1, desktopPoint.y, accuracy: 0.01)
        window.layoutIfNeeded()
        let format = UIGraphicsImageRendererFormat()
        format.scale = UIScreen.main.nativeScale
        format.opaque = true
        let capture = UIGraphicsImageRenderer(bounds: window.bounds, format: format).image { _ in
            _ = window.drawHierarchy(in: window.bounds, afterScreenUpdates: true)
        }
        let png = try XCTUnwrap(capture.pngData())
        let documents = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
        try FileManager.default.createDirectory(at: documents, withIntermediateDirectories: true)
        try png.write(to: documents.appendingPathComponent("Build51-Cursor.png"), options: .atomic)
        let source = try XCTUnwrap(CGImageSourceCreateWithData(png as CFData, nil))
        let pixels = try XCTUnwrap(CGImageSourceCreateImageAtIndex(source, 0, nil))
        XCTAssertEqual(pixels.width, Int(window.bounds.width * format.scale))
        XCTAssertEqual(pixels.height, Int(window.bounds.height * format.scale))
        let attachment = XCTAttachment(image: capture)
        attachment.name = "Build51 host arrow over controlled desktop"
        attachment.lifetime = .keepAlways
        add(attachment)
    }

    private func glyph(in overlay: HostCursorOverlayView) throws -> CAShapeLayer {
        try XCTUnwrap(overlay.layer.sublayers?.compactMap { $0 as? CAShapeLayer }.first)
    }

    private func cursor(x: Float, y: Float, shape: UInt8) -> TxdrHostCursor? {
        var data = Data()
        data.appendLE(UInt32(1))
        data.appendLE(x.bitPattern)
        data.appendLE(y.bitPattern)
        data.append(shape)
        return TxdrHostCursor(data: data)
    }
}

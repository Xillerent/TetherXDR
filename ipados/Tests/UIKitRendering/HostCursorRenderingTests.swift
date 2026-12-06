import UIKit
import XCTest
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
            overlay.setCursor(try XCTUnwrap(cursor(x: x, y: y, shape: 1)))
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

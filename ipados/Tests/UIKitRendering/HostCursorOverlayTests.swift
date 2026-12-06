import UIKit
import XCTest
@testable import TetherXDR

final class HostCursorOverlayTests: XCTestCase {
    @MainActor func testArrowHotspotFollowsVideoAndHidesWithoutInterceptingInput() throws {
        let overlay = HostCursorOverlayView(frame: CGRect(x: 0, y: 0, width: 300, height: 300))
        overlay.setVideoGeometry(size: CGSize(width: 200, height: 100), rotation: 0)
        overlay.setVideoVisible(true)
        var packet = Data()
        packet.appendLE(UInt32(1))
        packet.appendLE(Float(0.25).bitPattern)
        packet.appendLE(Float(0.75).bitPattern)
        packet.append(1)
        let cursor = try XCTUnwrap(TxdrHostCursor(data: packet))
        overlay.setCursor(cursor)
        let glyph = try XCTUnwrap(overlay.layer.sublayers?.compactMap { $0 as? CAShapeLayer }.first)
        XCTAssertFalse(glyph.isHidden)
        XCTAssertNotNil(glyph.path)
        XCTAssertNil(overlay.hitTest(CGPoint(x: 75, y: 188), with: nil))
        // 2:1 video has a 75-point letterbox above and below it.
        XCTAssertEqual(glyph.frame.minX + 1, 75, accuracy: 0.01)
        XCTAssertEqual(glyph.frame.minY + 1, 187.5, accuracy: 0.01)

        overlay.setVideoGeometry(size: CGSize(width: 200, height: 100), rotation: 90)
        XCTAssertEqual(glyph.frame.minX + 1, 112.5, accuracy: 0.01)
        XCTAssertEqual(glyph.frame.minY + 1, 75, accuracy: 0.01)
        packet[12] = 0
        overlay.setCursor(try XCTUnwrap(TxdrHostCursor(data: packet)))
        XCTAssertTrue(glyph.isHidden)
        overlay.setCursor(cursor)
        overlay.setVideoVisible(false)
        XCTAssertTrue(overlay.isHidden || glyph.isHidden)
        overlay.setCursor(nil)
        overlay.setVideoVisible(true)
        XCTAssertTrue(glyph.isHidden)
    }
}

import XCTest
@testable import TetherXDR

@MainActor
final class MobilePeripheralTests: XCTestCase {
    func testHardwareAndOverlayKeysShareStateWithoutReleasingEachOther() {
        var keys = PeripheralKeys()
        XCTAssertTrue(keys.update(0xe0, down: true))
        XCTAssertFalse(keys.update(0xe0, down: true))
        keys.overlay = [0xe0, 0x06]
        XCTAssertEqual(keys.combined, [0xe0, 0x06])
        keys.overlay = []
        XCTAssertEqual(keys.combined, [0xe0])
        XCTAssertTrue(keys.update(0x06, down: true))
        XCTAssertTrue(keys.update(0x06, down: false))
        XCTAssertFalse(keys.update(0xff, down: true))
        keys.overlay = [0x04]
        keys.releaseHardware()
        XCTAssertEqual(keys.combined, [0x04])
    }

    func testHardwareButtonsReleaseIndependentlyOfTouchButtons() {
        let view = DisplayMetalTouchView(frame: .zero)
        var buttons: [UInt8] = []
        view.onMouseEvent = { buttons.append($0.buttons) }
        view.setPeripheralButtons(1)
        XCTAssertTrue(buttons.isEmpty)
        view.setMouseInputEnabled(true)
        view.sendVirtualMouseButtons(2)
        view.setPeripheralButtons(1)
        view.setPeripheralButtons(1)
        view.setPeripheralButtons(0)
        view.setPeripheralButtons(0x1c)
        view.setMouseInputEnabled(false)
        XCTAssertEqual(buttons, [2, 3, 2, 0x1e, 0])
    }
}

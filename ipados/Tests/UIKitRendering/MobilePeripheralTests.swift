import XCTest
import MetalKit
import WebRTC
@testable import TetherXDR

@MainActor
final class MobilePeripheralTests: XCTestCase {
    func testWebRTCSlowHandshakeAndEarlierFailure() {
        var schedule = WebRTCRemoteClient.ReconnectDeadline()
        let timeout = WebRTCRemoteClient.ReconnectDeadline.handshakeTimeout
        XCTAssertGreaterThan(timeout, 18)
        XCTAssertTrue(schedule.schedule(now: 0, delay: timeout))
        XCTAssertFalse(schedule.schedule(now: 8, delay: timeout))
        XCTAssertEqual(schedule.due, timeout)
        XCTAssertTrue(schedule.schedule(now: 9, delay: 2))
        XCTAssertFalse(schedule.schedule(now: 10, delay: 2))
        XCTAssertEqual(schedule.due, 11)
        schedule.clear()
        XCTAssertNil(schedule.due)
        XCTAssertTrue(schedule.schedule(now: 12, delay: timeout))
    }

    func testPointerSelectionPersistsAndFallsBackWhenLockIsUnavailable() {
        let suite = "pointer.\(UUID())"
        let defaults = UserDefaults(suiteName: suite)!
        defer { defaults.removePersistentDomain(forName: suite) }
        var prefs = PointerPreferences.load(from: defaults)
        XCTAssertFalse(prefs.reverseWheel)
        XCTAssertEqual(prefs.wheelDelta(120), 120)
        prefs.reverseWheel = true
        XCTAssertEqual(prefs.wheelDelta(120), -120)
        XCTAssertEqual(prefs.wheelDelta(-120), 120)
        XCTAssertEqual(prefs.sensitivity, 40)
        XCTAssertEqual(prefs.presentation(active: true, locked: true), .windows)
        XCTAssertEqual(prefs.presentation(active: true, locked: false), .iPad)
        XCTAssertEqual(prefs.presentation(active: false, locked: true), .automatic)
        prefs.sensitivity = 17
        prefs.useIPadPointer = true
        prefs.save(to: defaults)
        XCTAssertEqual(PointerPreferences.load(from: defaults), prefs)
        XCTAssertEqual(prefs.presentation(active: true, locked: true), .iPad)
    }

    func testWheelNotchesAndDualDelivery() {
        var wheel = PeripheralWheel()
        XCTAssertNil(wheel.consume(.nan, from: .controller, at: 0))
        XCTAssertNil(wheel.consume(0, from: .continuous, at: 0))
        XCTAssertEqual(wheel.consume(12, from: .discrete, at: 1), 120)
        XCTAssertNil(wheel.consume(1, from: .controller, at: 1.01))
        XCTAssertEqual(wheel.consume(-8, from: .discrete, at: 1.02), -120)
        XCTAssertEqual(wheel.consume(1, from: .controller, at: 2), 120)
        XCTAssertNil(wheel.consume(10, from: .discrete, at: 2.02))
        XCTAssertEqual(wheel.consume(-1, from: .controller, at: 2.03), -120)
        XCTAssertEqual(wheel.consume(40, from: .continuous, at: 3), 120)
        XCTAssertEqual(wheel.consume(-0.25, from: .continuous, at: 3.01), nil)
        XCTAssertEqual(wheel.consume(-0.25, from: .continuous, at: 3.02), -1)
        XCTAssertEqual(wheel.consume(1e30, from: .controller, at: 4), 1920)
        XCTAssertEqual(TxdrMouseWheel(delta: -120).encode(), Data([0x88, 0xff]))
        XCTAssertEqual(TxdrMouseWheel(delta: 120).encode(), Data([0x78, 0]))
    }

    func testWheelOnlyRecognizersAndInputSuspension() throws {
        let surface = UIView()
        let input = MobilePeripheralInput()
        input.installScrollGestures(on: surface)
        let pans = try XCTUnwrap(surface.gestureRecognizers as? [UIPanGestureRecognizer])
        XCTAssertEqual(pans.map(\.allowedScrollTypesMask), [.discrete, .continuous])
        XCTAssertTrue(pans.allSatisfy { $0.allowedTouchTypes.isEmpty && !$0.cancelsTouchesInView })
        var forwarded = [Int16]()
        input.onWheel = { forwarded.append($0) }
        input.canForward = { true }
        input.forwardWheel(1, from: .discrete)
        input.refresh(mouseEnabled: true)
        input.forwardWheel(1, from: .discrete)
        input.canForward = { false }
        input.forwardWheel(1, from: .discrete)
        input.refresh(mouseEnabled: false)
        input.canForward = { true }
        input.forwardWheel(1, from: .discrete)
        XCTAssertEqual(forwarded, [120])
    }

    func testSmallMotionsAccumulateAtMinimumAndMaximumSpeed() {
        var movement = MouseMotionAccumulator()
        var total = 0
        for _ in 0..<200 {
            total += Int(movement.consume(1, 0, sensitivity: 5)?.dx ?? 0)
        }
        XCTAssertEqual(total, 10)
        XCTAssertEqual(movement.consume(-4, 2, sensitivity: 200), TxdrMouseDelta(dx: -8, dy: -4))
        XCTAssertNil(movement.consume(.infinity, 2, sensitivity: 100))
    }

    func testRapidRepeatedKeysSurviveShortSendFailures() {
        var queue = KeyboardOutbox()
        var keys = PeripheralKeys()
        var accepted: [[UInt8]] = []
        var expected: [[UInt8]] = []
        for index in 0..<5000 {
            let code: UInt8 = index % 3 == 0 ? 0x05 : 0x04
            for down in [true, false] {
                XCTAssertTrue(keys.update(code, down: down))
                let state = keys.combined
                expected.append(state)
                queue.enqueue(state)
                queue.enqueue(state)
                queue.flush { packet in
                    guard (index + (down ? 1 : 0)) % 7 != 0 else { return false }
                    accepted.append(packet)
                    return true
                }
            }
        }
        queue.flush { accepted.append($0); return true }
        XCTAssertFalse(queue.needsRetry)
        XCTAssertTrue(queue.accepted.isEmpty)
        XCTAssertEqual(accepted.count, 10000)
        XCTAssertTrue(accepted == expected)
    }

    func testTypingOrderAndShortcutRelease() {
        var keys = PeripheralKeys()
        for key: UInt8 in [0xe1, 0x1d, 0x04] { XCTAssertTrue(keys.update(key, down: true)) }
        XCTAssertEqual(keys.combined, [0xe1, 0x1d, 0x04])
        XCTAssertTrue(keys.update(0x1d, down: false))
        XCTAssertEqual(keys.combined, [0xe1, 0x04])
        keys.releaseHardware()
        XCTAssertTrue(keys.combined.isEmpty)
    }

    func testInitialWebRTCCadenceDoesNotDependOnTrackOrder() {
        var cadence = WebRTCDisplayCadence()
        XCTAssertEqual(cadence.framesPerSecond(requested: 120, maximum: 120), 120)
        let metal = MTKView(frame: .zero)
        metal.isPaused = true
        metal.preferredFramesPerSecond = 30
        func apply(track: Bool = true, visible: Bool = true, suspended: Bool = false) {
            cadence.apply(to: metal, requested: 120, maximum: 120,
                          hasTrack: track, visible: visible, suspended: suspended)
        }
        apply()
        XCTAssertFalse(metal.isPaused, "The first video frame must be accepted before HelloAck")
        XCTAssertEqual(metal.preferredFramesPerSecond, 120)
        cadence.negotiated = 120
        apply(track: false)
        XCTAssertTrue(metal.isPaused)
        apply()
        XCTAssertFalse(metal.isPaused, "HelloAck may precede track attachment")
        XCTAssertEqual(cadence.framesPerSecond(requested: 0, maximum: 120), 120)
        XCTAssertEqual(cadence.framesPerSecond(requested: 120, maximum: 60), 60)
        cadence.negotiated = 30
        XCTAssertEqual(cadence.framesPerSecond(requested: 120, maximum: 120), 30)
        cadence.negotiated = nil
        XCTAssertEqual(cadence.framesPerSecond(requested: 120, maximum: 120), 120)
        for _ in 0..<2 {
            apply(visible: false)
            XCTAssertTrue(metal.isPaused)
            apply()
            XCTAssertFalse(metal.isPaused)
            apply(suspended: true)
            XCTAssertTrue(metal.isPaused)
            apply()
            XCTAssertFalse(metal.isPaused)
        }
    }

    func testWebRTCRendererReopensFrameIngress() throws {
        let video = RTCMTLVideoView(frame: CGRect(x: 0, y: 0, width: 640, height: 360))
        guard let metal = video.subviews.compactMap({ $0 as? MTKView }).first else {
            throw XCTSkip("No native RTC Metal view on this simulator")
        }
        let cadence = WebRTCDisplayCadence(negotiated: 120)
        for visible in [false, true, false, true] {
            cadence.apply(to: metal, requested: 120, maximum: 120, hasTrack: true,
                          visible: visible, suspended: false)
            XCTAssertEqual(metal.isPaused, !visible)
            XCTAssertEqual(metal.preferredFramesPerSecond, 120)
        }
    }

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

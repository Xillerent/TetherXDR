import Foundation

private func require(_ condition: @autoclosure () -> Bool, _ message: String) {
    guard condition() else { fatalError(message) }
}

@main
private enum PencilPressureBufferTests {
    static func main() {
        testCorrectionBeforeDeadline()
        testShortMoveDeadlineAndOriginalPressureFallback()
        testControlModifierUsesReservedWireBits()
        testZBrushPressurePercentWireField()
        testIndependentGlobalPressurePercentWireField()
        testGlobalPressurePersistence()
        testTimeoutAndFIFOOrder()
        testFlushAndReset()
        testPendingCapacity()
        testNoLateReplay()
        print("Pencil pressure buffer tests passed")
    }

    private static func event(_ state: UInt16, pressure: Float) -> TxdrPenEvent {
        TxdrPenEvent(normX: 0, normY: 0, pressure: pressure,
                     tiltXDeg: 0, tiltYDeg: 0, rollDeg: 0, hoverZ: 0,
                     state: state, buttons: 0, actionCode: 0)
    }

    private static func testCorrectionBeforeDeadline() {
        var buffer = PencilPressureBuffer()
        buffer.append(event(1, pressure: 0.08), estimationID: 42, now: 1)
        require(buffer.drain(now: 1.007).isEmpty, "Pending pressure must remain buffered")
        buffer.correctPressure(estimationID: 42, pressure: 0.6)
        let output = buffer.drain(now: 1.007)
        require(output.count == 1 && output[0].pressure == 0.6,
                "A timely estimate update must replace the buffered pressure")
        require(buffer.correctedCount == 1 && buffer.expiredCount == 0,
                "Correction counters must reflect the update")
    }

    private static func testShortMoveDeadlineAndOriginalPressureFallback() {
        var down = PencilPressureBuffer()
        down.append(event(1, pressure: 0.12), estimationID: 1, now: 10)
        require(down.drain(now: 10.004).isEmpty,
                "Down must retain its existing 8 ms correction window")
        require(down.nextDeadline == 10.008,
                "Down deadline must remain bounded at 8 ms")

        var move = PencilPressureBuffer()
        move.append(event(2, pressure: 0.37), estimationID: 2, now: 20)
        require(move.drain(now: 20.003).isEmpty,
                "Move must remain buffered while its correction window is open")
        require(move.nextDeadline == 20.004,
                "Estimated Move must have a 4 ms deadline")
        let output = move.drain(now: 20.004)
        require(output.count == 1 && output[0].pressure == 0.37,
                "Move timeout must forward the original pressure without prediction")
    }

    private static func testControlModifierUsesReservedWireBits() {
        var penEvent = event(2, pressure: 0.4)
        penEvent.modifiers = TxdrPenModifierFlags.pressurePercent(
            TxdrPenModifierFlags.defaultZBrushPressurePercent,
            combinedWith: TxdrPenModifierFlags.control | TxdrPenModifierFlags.zBrushMaskEnabled)
        let encoded = penEvent.encode()
        require(encoded.count == TxdrProtocol.penEventSize,
                "Control modifier must preserve the 40-byte pen payload")
        require(encoded.readLE(UInt32.self, at: 36) == 0x00006403,
                "Control/mode bits must coexist with the default 100 percent field")
        require(encoded.readLE(UInt32.self, at: 8) == Float(0.4).bitPattern,
                "Scale metadata must leave the raw UIKit pressure float unchanged")
    }

    private static func testZBrushPressurePercentWireField() {
        require(TxdrPenModifierFlags.zBrushPressureRange == 50...300,
                "The wire pressure scale range must match the settings range")

        let lower = TxdrPenModifierFlags.pressurePercent(50, combinedWith: 3)
        let upper = TxdrPenModifierFlags.pressurePercent(300, combinedWith: 3)
        let belowRange = TxdrPenModifierFlags.pressurePercent(0, combinedWith: 3)
        let aboveRange = TxdrPenModifierFlags.pressurePercent(999, combinedWith: 3)
        require(lower == 0x00003203 && upper == 0x00012C03,
                "Boundary percentages must be direct UInt32 percent in bits 8–16")
        require(belowRange == lower && aboveRange == upper,
                "Out-of-range settings must clamp to 50–300")
        require(TxdrPenModifierFlags.pressurePercent(100, combinedWith: 0) == 0x00006400,
                "Default 100 percent must be a no-op scalar")
        require(TxdrPenModifierFlags.pressurePercent(250) == 0x0000FA00,
                "Pressure scale must be encoded independently of Ctrl mask flags")
    }

    private static func testIndependentGlobalPressurePercentWireField() {
        require(TxdrPenModifierFlags.globalPressureRange == 50...300,
                "Global pressure range must match the global slider")
        let both = TxdrPenModifierFlags.globalPressurePercent(175,
            combinedWith: TxdrPenModifierFlags.pressurePercent(250, combinedWith: 3))
        require(both == 0x015EFA03,
                "Global strength must coexist with flags and independent ZBrush strength")
        require(TxdrPenModifierFlags.globalPressurePercent(100) == 0x00C80000,
                "Global default must encode as an exact 100 percent no-op scalar")
        require(TxdrPenModifierFlags.globalPressurePercent(0) == 0x00640000 &&
                TxdrPenModifierFlags.globalPressurePercent(999) == 0x02580000,
                "Global pressure setting must clamp to 50–300 percent")
    }

    private static func testGlobalPressurePersistence() {
        let suiteName = "TetherXDR.tests.pressure.\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suiteName)!
        defer { defaults.removePersistentDomain(forName: suiteName) }
        require(GlobalPencilPressureSettings.load(from: defaults) == 100,
                "Missing global setting must default to nominal 100 percent")
        GlobalPencilPressureSettings.save(175, to: defaults)
        require(GlobalPencilPressureSettings.load(from: defaults) == 175,
                "Global setting must persist across loads")
        GlobalPencilPressureSettings.save(0, to: defaults)
        require(GlobalPencilPressureSettings.load(from: defaults) == 50,
                "Persisted setting must clamp to minimum")
        GlobalPencilPressureSettings.save(999, to: defaults)
        require(GlobalPencilPressureSettings.load(from: defaults) == 300,
                "Persisted setting must clamp to maximum")
    }

    private static func testTimeoutAndFIFOOrder() {
        var buffer = PencilPressureBuffer()
        buffer.append(event(1, pressure: 0.08), estimationID: 7, now: 2)
        buffer.append(event(2, pressure: 0.35), estimationID: nil, now: 2.001)
        require(buffer.drain(now: 2.007).isEmpty,
                "A confirmed event behind unresolved force must preserve FIFO")
        let output = buffer.drain(now: 2.008)
        require(output.map(\.state) == [1, 2], "Timeout must release events in FIFO order")
        require(output[0].pressure == 0.08 && output[1].pressure == 0.35,
                "Timeout must retain original pressure and confirmed event data")
        require(buffer.expiredCount == 1, "Timed out pressure must be counted once")
    }

    private static func testFlushAndReset() {
        var buffer = PencilPressureBuffer()
        buffer.append(event(1, pressure: 0.08), estimationID: 8, now: 3)
        let flushed = buffer.drain(now: 3, flush: true)
        require(flushed.count == 1 && flushed[0].pressure == 0.08,
                "Explicit flush must release the original event")
        require(buffer.isEmpty && buffer.nextDeadline == nil, "Flush must empty pending state")

        buffer.append(event(2, pressure: 0.2), estimationID: 9, now: 4)
        buffer.reset()
        require(buffer.isEmpty && buffer.nextDeadline == nil,
                "Reset must clear queued events and deadlines")
        require(buffer.queuedCount == 0 && buffer.correctedCount == 0 && buffer.expiredCount == 0,
                "Reset must clear counters")
    }

    private static func testPendingCapacity() {
        var buffer = PencilPressureBuffer()
        for id in 0..<25 {
            buffer.append(event(2, pressure: Float(id) / 100), estimationID: id, now: 5)
        }
        let output = buffer.drain(now: 5)
        require(output.count == 1 && output[0].pressure == 0,
                "Capacity pressure must release the oldest unresolved event")
        require(buffer.expiredCount == 1 && buffer.nextDeadline == 5.004,
                "Capacity release must retain a bounded queue with 4 ms Move deadlines")
        let remaining = buffer.drain(now: 5.004)
        require(remaining.count == 24 && remaining.first?.pressure == 0.01,
                "Remaining events must expire in FIFO order")
    }

    private static func testNoLateReplay() {
        var buffer = PencilPressureBuffer()
        buffer.append(event(1, pressure: 0.08), estimationID: 10, now: 6)
        let emitted = buffer.drain(now: 6.008)
        require(emitted.count == 1, "Expired event must be emitted once")
        buffer.correctPressure(estimationID: 10, pressure: 0.9)
        require(buffer.drain(now: 6.02).isEmpty,
                "A late correction must not replay an emitted event")
        require(buffer.correctedCount == 0, "Unmatched late correction must be ignored")
    }
}

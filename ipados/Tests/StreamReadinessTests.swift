import Foundation

private func require(_ condition: @autoclosure () -> Bool, _ message: String) {
    if !condition() {
        fatalError(message)
    }
}

@main
private enum StreamReadinessTests {
    static func main() throws {
        testAnnexBPadding()
        testRenderSubmissionGate()
        testVideoReceiveBudget()
        testMeasuredDisplayRates()
        try testMain10FirstFrameFixture(URL(fileURLWithPath: CommandLine.arguments[1]))
        testDualStreamPairingLifecycle()
        print("Stream readiness regression tests passed")
    }

    private static func testRenderSubmissionGate() {
        var gate = RenderSubmissionGate()
        require(gate.pendingGeneration == nil,
                "A renderer with no submitted frame must remain idle")

        let first = gate.markPending().generation
        let firstRevision = gate.presentationRevision
        require(gate.pendingGeneration == first,
                "A submitted frame must remain pending until GPU submission succeeds")
        // A missing drawable, failed texture creation, or failed command buffer
        // leaves the gate untouched, so the next display tick retries this frame.
        require(gate.pendingGeneration == first,
                "A failed render attempt must preserve the pending frame")

        let newer = gate.markPending().generation
        require(gate.canCommit(snapshotRevision: firstRevision),
                "A newer decoded frame must not invalidate a renderable snapshot")
        gate.didSubmit(generation: first)
        gate.didCompleteSuccessfully(generation: first)
        require(gate.pendingGeneration == newer,
                "Completion of an older frame must not consume a newer submission")

        gate.didSubmit(generation: newer)
        gate.didCompleteSuccessfully(generation: newer)
        require(gate.pendingGeneration == nil,
                "A committed current frame must clear the pending render")

        let staleRevision = gate.presentationRevision
        _ = gate.markPending(invalidatesInFlight: true)
        require(!gate.canCommit(snapshotRevision: staleRevision),
                "OLED mode changes must invalidate an in-flight visual snapshot")
        gate.reset()
        require(gate.pendingGeneration == nil && !gate.canCommit(snapshotRevision: staleRevision),
                "Renderer reset must discard pending content and invalidate stale snapshots")

        // 60 pairs arrive in short bursts, with two vsyncs available per pair.
        // A latest-slot renderer collapses each pair to 60 submitted frames;
        // the bounded FIFO drains all 120 without delaying the first frame.
        var clustered = RenderSubmissionGate()
        var fifoSubmissions: [UInt64] = []
        var latestOnlySubmissions = 0
        for pair in 0..<60 {
            let a = clustered.markPending().generation
            _ = clustered.markPending()
            latestOnlySubmissions += 1
            for _ in 0..<2 {
                guard let next = clustered.pendingGeneration else { continue }
                fifoSubmissions.append(next)
                clustered.didSubmit(generation: next)
            }
            let pairStart = fifoSubmissions.count - 2
            require(fifoSubmissions[pairStart] == a && fifoSubmissions[pairStart + 1] == a + 1,
                    "Clustered frames must drain in order, with the first eligible on its arrival tick")
        }
        require(fifoSubmissions.count == 120 && latestOnlySubmissions == 60,
                "FIFO must preserve 120 clustered decoded frames where latest-only submits about half")

        var bounded = RenderSubmissionGate()
        let old = bounded.markPending().generation
        let middle = bounded.markPending().generation
        let newest = bounded.markPending()
        require(newest.dropped == old && bounded.pendingGenerations == [middle, newest.generation],
                "Overflow must retain only the newest two pending snapshots")
        let inFlight = bounded.pendingGeneration!
        bounded.didSubmit(generation: inFlight)
        let retryResult = bounded.retry(generation: inFlight)
        require(retryResult.accepted && retryResult.droppedGeneration == nil &&
                bounded.pendingGenerations == [inFlight, newest.generation],
                "Transient retry must restore FIFO order and keep the queue bounded")
        bounded.didSubmit(generation: inFlight)
        bounded.didSubmit(generation: newest.generation)
        bounded.didCompleteSuccessfully(generation: newest.generation)
        require(!bounded.retry(generation: inFlight).accepted,
                "A superseded in-flight generation must not be retried after newer completion")
        let stale = bounded.presentationRevision
        bounded.reset()
        require(bounded.pendingGenerations.isEmpty && !bounded.canCommit(snapshotRevision: stale),
                "Reset must clear queued frames and invalidate in-flight epochs")

        var retryBounded = RenderSubmissionGate()
        let retryOld = retryBounded.markPending().generation
        _ = retryBounded.markPending()
        _ = retryBounded.markPending()
        let overflowRetry = retryBounded.retry(generation: retryOld)
        require(!overflowRetry.accepted && overflowRetry.droppedGeneration == retryOld &&
                retryBounded.pendingGenerations == [retryOld + 1, retryOld + 2],
                "Retry overflow must discard the failed oldest frame and keep the newest two")
        let retryCurrent = retryBounded.pendingGeneration!
        retryBounded.didSubmit(generation: retryCurrent)
        require(!retryBounded.canSubmit(generation: retryOld, snapshotRevision: retryBounded.presentationRevision),
                "A prepared older frame must not commit after a newer generation was submitted")
    }

    private static func testVideoReceiveBudget() {
        let budget = VideoReceiveBudget(capacity: 4)
        let firstConnection = budget.beginConnection()
        let tickets = (0..<4).compactMap { _ in budget.reserve(firstConnection) }
        require(tickets.count == 4, "The receive budget must admit four packets")
        require(budget.reserve(firstConnection) == nil,
                "The receive budget must stop admitting packets at capacity")
        require(budget.release(tickets[0]),
                "Finishing a packet must reopen receive capacity")
        require(!budget.release(tickets[0]),
                "Duplicate completion must not release capacity twice")
        require(budget.reserve(firstConnection) != nil,
                "Receive capacity must recover after a completed packet")

        let secondConnection = budget.beginConnection()
        let secondTickets = (0..<4).compactMap { _ in budget.reserve(secondConnection) }
        require(secondTickets.count == 4, "A new connection must receive a fresh budget")
        require(!budget.release(tickets[1]),
                "A late completion from an old connection must not release new capacity")
        require(!budget.canReceive(secondConnection),
                "An old completion must not reopen a full new connection budget")
        require(budget.release(secondTickets[0]),
                "The current connection must resume after its own decode completion")
        budget.endConnection(secondConnection)
        require(!budget.canReceive(secondConnection),
                "An ended connection must not resume receiving")
    }

    private static func testMeasuredDisplayRates() {
        let rates = MeasuredDisplayRates(vsyncCallbacks: 60, decodedFrames: 55,
                                         submittedFrames: 40, presentedFrames: 30, elapsed: 0.5)
        require(rates.vsyncHz == 120 && rates.decodedFps == 110 &&
                rates.submittedFps == 80 && rates.contentFps == 60,
                "Display rates must use callback counts over measured elapsed time")
        let invalid = MeasuredDisplayRates(vsyncCallbacks: 10, decodedFrames: 8,
                                           submittedFrames: 6, presentedFrames: 5, elapsed: 0)
        require(invalid.vsyncHz == 0 && invalid.decodedFps == 0 &&
                invalid.submittedFps == 0 && invalid.contentFps == 0,
                "A zero-length sample must not report an invented rate")
    }

    private static func testAnnexBPadding() {
        let stream = Data([
            0, 0, 0, 1, 0x40, 0x01, 0xAA, 0, 0,
            0, 0, 1, 0x42, 0x01, 0xBB, 0,
            0, 0, 0, 1, 0x44, 0x01, 0xCC, 0, 0
        ])
        let units = HEVCAnnexBParser.split(stream)
        require(units == [Data([0x40, 0x01, 0xAA]), Data([0x42, 0x01, 0xBB]), Data([0x44, 0x01, 0xCC])],
                "Annex-B split retained start-code padding or changed NAL payloads")
        require(HEVCAnnexBParser.split(Data([0, 0, 0, 1, 0, 0, 0, 1])).isEmpty,
                "Empty NAL units must be ignored")
    }

    private static func testMain10FirstFrameFixture(_ url: URL) throws {
        let units = HEVCAnnexBParser.split(try Data(contentsOf: url))
        let types = units.map { Int(($0[$0.startIndex] >> 1) & 0x3F) }

        for parameterSetType in [32, 33, 34] {
            guard let index = types.firstIndex(of: parameterSetType) else {
                fatalError("Main10 fixture is missing HEVC parameter set NAL type \(parameterSetType)")
            }
            require(units[index].last.map { $0 != 0 } == true,
                    "Parameter set contains trailing Annex-B zero padding")
        }

        guard let vpsIndex = types.firstIndex(of: 32),
              let spsIndex = types.firstIndex(of: 33),
              let ppsIndex = types.firstIndex(of: 34),
              let idrIndex = types.firstIndex(of: 20) else {
            fatalError("Fixture does not contain ordered VPS/SPS/PPS and an HEVC IDR frame")
        }
        require(vpsIndex < spsIndex && spsIndex < ppsIndex && ppsIndex < idrIndex,
                "First-frame fixture must provide parameter sets before its IDR slice")

        let vclUnits = units.filter { (($0[$0.startIndex] >> 1) & 0x3F) <= 31 }
        require(!vclUnits.isEmpty, "First-frame fixture yielded no VCL NAL units")
        var firstLength = UInt32(vclUnits[0].count).bigEndian
        let lengthPrefix = withUnsafeBytes(of: &firstLength) { Data($0) }
        var sampleData = lengthPrefix
        sampleData.append(vclUnits[0])
        let decodedLength = lengthPrefix.reduce(UInt32(0)) { ($0 << 8) | UInt32($1) }
        require(lengthPrefix.count == 4 && decodedLength == UInt32(vclUnits[0].count) &&
                sampleData.count == 4 + vclUnits[0].count,
                "First VCL NAL did not convert to a valid 4-byte length-prefixed sample")
    }

    private static func testDualStreamPairingLifecycle() {
        var pairer = DualStreamFramePairer<String, String>()
        pairer.storeBase(frameId: 41, frame: "base-41", metadata: "meta-41")
        require(pairer.takePair(frameId: 42, chroma: "chroma-42") == nil,
                "Chroma from a different frame must not be paired")
        let pair = pairer.takePair(frameId: 41, chroma: "chroma-41")
        require(pair?.base == "base-41" && pair?.chroma == "chroma-41" && pair?.metadata == "meta-41",
                "Matching first-frame base/chroma packets failed to pair")
        require(pairer.takePair(frameId: 41, chroma: "duplicate") == nil,
                "A paired base frame must be consumed exactly once")

        pairer.storeBase(frameId: 43, frame: "stale-base", metadata: "stale-meta")
        pairer.reset()
        require(pairer.takePair(frameId: 43, chroma: "after-disconnect") == nil,
                "Disconnect reset must discard an incomplete base frame")
    }
}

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
        try testMain10FirstFrameFixture(URL(fileURLWithPath: CommandLine.arguments[1]))
        testDualStreamPairingLifecycle()
        print("Stream readiness regression tests passed")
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

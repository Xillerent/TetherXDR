import Foundation

/// Mirrors protocol/tetherxdr_protocol.h (little-endian, packed binary layout).
enum TxdrProtocol {
    static let magic: UInt32 = 0x52445854 // "TXDR"
    static let version: UInt16 = 0x0001
    static let defaultTcpPort: UInt16 = 27420
    static let defaultUdpPort: UInt16 = 27421
    static let wirelessTcpPort: UInt16 = 27421
    static let relayTcpPort: UInt16 = 27422

    static let headerSize = 32
    static let videoMetaSize = 48
    static let audioMetaSize = 16
    static let pingPongSize = 24
    static let helloReqSize = 80
    static let helloAckSize = 24
    static let configUpdateSize = 16
    static let penEventSize = 40
    static let touchBatchHeaderSize = 4
    static let touchPointSize = 28
    static let clientStatsSize = 45
    static let virtualKeyboardKeyCount = 87
    static let maxInputTextBytes = 4096
    static let displayStateSize = 8
    static let linkDiagnosticsSize = 32
}

enum TxdrPacketType: UInt16 {
    case helloReq     = 0x0001
    case helloAck     = 0x0002
    case configUpdate = 0x0003
    case ping         = 0x0004
    case pong         = 0x0005
    case videoFrame   = 0x0010
    case keyframeReq  = 0x0011
    case audioPacket  = 0x0020
    case inputPen     = 0x0030
    case inputTouch   = 0x0031
    case inputReset   = 0x0032
    case inputKeyboard = 0x0033
    case displayTargetsRequest = 0x0034
    case displayTargets = 0x0035
    case selectDisplayTarget = 0x0036
    case displayTargetStatus = 0x0037
    case inputText = 0x0038
    case inputTextResult = 0x0039
    case inputMouse = 0x003A
    case hostCursor = 0x003B
    case hostCursorImage = 0x003C
    case hostCursorPosition = 0x003D
    case clientStats  = 0x0040
    case setupStatus = 0x0052
    case clientBackground = 0x0053
    case hostDisconnectReq = 0x0054
    case hostDisconnectAck = 0x0055
    case wirelessProfile = 0x0056
    case wirelessPairingReq = 0x0057
    case wirelessPairingInfo = 0x0058
    case displayState = 0x0050
    case linkDiagnostics = 0x0051
}

enum TxdrVideoCodec: UInt8 {
    case hevc8Bit  = 1
    case hevc10Bit = 2
    case av110Bit  = 3
    case h264      = 4
}

enum TxdrChromaMode: UInt8 {
    case yuv420            = 0
    case dualHw444BaseY    = 1
    case dualHw444ChromaUV = 2
    case singleStream444   = 3
}

enum TxdrColorSpace: UInt8 {
    case srgbRec709    = 0
    case displayP3Sdr  = 1
    case bt2020PqHdr10 = 2
}

enum TxdrDisplayPowerState: UInt8 {
    case active          = 0
    case pcLockedOrSleep = 1
    case idleOledBlack   = 2
    case disconnecting   = 3
}

struct TxdrVideoFlags: OptionSet {
    let rawValue: UInt8
    static let keyframe  = TxdrVideoFlags(rawValue: 1 << 0)
    static let hasConfig = TxdrVideoFlags(rawValue: 1 << 1)
    static let fullRange = TxdrVideoFlags(rawValue: 1 << 2)
    static let pairEnd   = TxdrVideoFlags(rawValue: 1 << 3)
}

struct TxdrPacketHeader {
    var magic: UInt32 = TxdrProtocol.magic
    var version: UInt16 = TxdrProtocol.version
    var type: UInt16
    var flags: UInt32 = 0
    var payloadSize: UInt32
    var seqId: UInt64
    var timestampUs: UInt64

    init(type: TxdrPacketType, flags: UInt32 = 0, payloadSize: UInt32, seqId: UInt64, timestampUs: UInt64) {
        self.type = type.rawValue
        self.flags = flags
        self.payloadSize = payloadSize
        self.seqId = seqId
        self.timestampUs = timestampUs
    }

    init?(data: Data) {
        guard data.count >= TxdrProtocol.headerSize else { return nil }
        let m = data.readLE(UInt32.self, at: 0)
        guard m == TxdrProtocol.magic else { return nil }
        self.magic = m
        self.version = data.readLE(UInt16.self, at: 4)
        self.type = data.readLE(UInt16.self, at: 6)
        self.flags = data.readLE(UInt32.self, at: 8)
        self.payloadSize = data.readLE(UInt32.self, at: 12)
        self.seqId = data.readLE(UInt64.self, at: 16)
        self.timestampUs = data.readLE(UInt64.self, at: 24)
    }

    func encode() -> Data {
        var d = Data(capacity: TxdrProtocol.headerSize)
        d.appendLE(magic)
        d.appendLE(version)
        d.appendLE(type)
        d.appendLE(flags)
        d.appendLE(payloadSize)
        d.appendLE(seqId)
        d.appendLE(timestampUs)
        return d
    }
}

struct TxdrHelloReq {
    static let webRTCImmediatePlayoutCapability: UInt32 = 1 << 6
    static let webRTCCursorOverlayCapability: UInt32 = 1 << 7
    static let webRTCNativeCursorCapability: UInt32 = 1 << 8

    var nativeWidth: UInt16
    var nativeHeight: UInt16
    var maxRefreshHz: UInt16
    var scaleX100: UInt16
    var capabilityFlags: UInt32
    var edrHeadroomX100: UInt32
    var deviceName: String

    func encode(webRTCQuality: TxdrWebRTCQuality? = nil) -> Data {
        let qualitySize = webRTCQuality.map { $0.targetBitrateMbps > 0 ? 10 : 8 } ?? 0
        var d = Data(capacity: TxdrProtocol.helloReqSize + qualitySize)
        d.appendLE(nativeWidth)
        d.appendLE(nativeHeight)
        d.appendLE(maxRefreshHz)
        d.appendLE(scaleX100)
        d.appendLE(capabilityFlags)
        d.appendLE(edrHeadroomX100)
        var nameBytes = [UInt8](repeating: 0, count: 64)
        let utf8 = Array(deviceName.utf8.prefix(63))
        for i in 0..<utf8.count { nameBytes[i] = utf8[i] }
        d.append(contentsOf: nameBytes)
        if let quality = webRTCQuality {
            d.appendLE(quality.width)
            d.appendLE(quality.height)
            d.appendLE(quality.fps)
            d.appendLE(quality.colorQuality)
            if quality.targetBitrateMbps > 0 {
                d.appendLE(quality.targetBitrateMbps)
            }
        }
        return d
    }
}

struct TxdrWebRTCQuality: Equatable {
    var width: UInt16 = 0
    var height: UInt16 = 0
    var fps: UInt16 = 0
    var colorQuality: UInt16 = 0
    var targetBitrateMbps: UInt16 = 0
}

struct TxdrHelloAck {
    var streamWidth: UInt16
    var streamHeight: UInt16
    var refreshHz: UInt16
    var codec: TxdrVideoCodec
    var chromaMode: TxdrChromaMode
    var colorSpace: TxdrColorSpace
    var audioEnabled: Bool
    var transportActive: UInt8
    var supportsManualDisconnect: Bool
    var supportsVirtualKeyboard: Bool
    var supportsDisplayTargets: Bool
    var supportsInputText: Bool
    var supportsMouseInput: Bool
    var targetBitrateKbps: UInt32
    var hostTimeUs: UInt64

    init?(data: Data) {
        guard data.count >= TxdrProtocol.helloAckSize else { return nil }
        self.streamWidth = data.readLE(UInt16.self, at: 0)
        self.streamHeight = data.readLE(UInt16.self, at: 2)
        self.refreshHz = data.readLE(UInt16.self, at: 4)
        self.codec = TxdrVideoCodec(rawValue: data[data.startIndex + 6]) ?? .hevc10Bit
        self.chromaMode = TxdrChromaMode(rawValue: data[data.startIndex + 7]) ?? .yuv420
        self.colorSpace = TxdrColorSpace(rawValue: data[data.startIndex + 8]) ?? .displayP3Sdr
        self.audioEnabled = data[data.startIndex + 9] != 0
        self.transportActive = data[data.startIndex + 10]
        let features = data[data.startIndex + 11]
        self.supportsManualDisconnect = features & 1 != 0
        self.supportsVirtualKeyboard = features & 2 != 0
        self.supportsDisplayTargets = features & 4 != 0
        self.supportsInputText = features & 8 != 0
        self.supportsMouseInput = features & 16 != 0
        self.targetBitrateKbps = data.readLE(UInt32.self, at: 12)
        self.hostTimeUs = data.readLE(UInt64.self, at: 16)
    }
}

struct TxdrLinkDiagnostics {
    var transportActive: UInt8
    var negotiatedRateState: UInt8
    var negotiatedRateKnown: Bool { negotiatedRateState != 0 }
    var physicalCapabilityKnown: Bool
    var codec: TxdrVideoCodec
    var streamWidth: UInt16
    var streamHeight: UInt16
    var refreshHz: UInt16
    var colorSpace: TxdrColorSpace
    var chromaMode: TxdrChromaMode
    var targetBitrateKbps: UInt32
    var measuredPayloadKbps: UInt32
    var linkRateMbps: UInt32
    var physicalRateMbps: UInt32
    var hostOutputFps: Float
    var verdictState: UInt8 = 0
    var verdictReasons: UInt16 = 0
    var hasCanonicalVerdict = false
    var roundTripUs: UInt32?
    var retransmitPpm: UInt32?

    init?(data: Data) {
        guard data.count >= TxdrProtocol.linkDiagnosticsSize else { return nil }
        transportActive = data[data.startIndex]
        negotiatedRateState = data[data.startIndex + 1]
        physicalCapabilityKnown = data[data.startIndex + 2] != 0
        codec = TxdrVideoCodec(rawValue: data[data.startIndex + 3]) ?? .hevc10Bit
        streamWidth = data.readLE(UInt16.self, at: 4)
        streamHeight = data.readLE(UInt16.self, at: 6)
        refreshHz = data.readLE(UInt16.self, at: 8)
        colorSpace = TxdrColorSpace(rawValue: data[data.startIndex + 10]) ?? .displayP3Sdr
        chromaMode = TxdrChromaMode(rawValue: data[data.startIndex + 11]) ?? .yuv420
        targetBitrateKbps = data.readLE(UInt32.self, at: 12)
        measuredPayloadKbps = data.readLE(UInt32.self, at: 16)
        linkRateMbps = data.readLE(UInt32.self, at: 20)
        physicalRateMbps = data.readLE(UInt32.self, at: 24)
        hostOutputFps = Float(bitPattern: data.readLE(UInt32.self, at: 28))
        if data.count >= 36 {
            hasCanonicalVerdict = true
            verdictState = data[data.startIndex + 32]
            verdictReasons = data.readLE(UInt16.self, at: 34)
        }
        if data.count >= 44 {
            let rtt = data.readLE(UInt32.self, at: 36)
            let retransmits = data.readLE(UInt32.self, at: 40)
            roundTripUs = rtt > 0 ? rtt : nil
            retransmitPpm = retransmits <= 1_000_000 ? retransmits : nil
        }
    }
}

struct TxdrVideoFrameMeta {
    var frameId: UInt32
    var width: UInt16
    var height: UInt16
    var codec: TxdrVideoCodec
    var chromaMode: TxdrChromaMode
    var colorSpace: TxdrColorSpace
    var flags: TxdrVideoFlags
    var captureUs: UInt32
    var convertUs: UInt32
    var encodeUs: UInt32
    var captureQpcUs: UInt64
    var sendQpcUs: UInt64
    var bitrateKbps: UInt32

    init?(data: Data) {
        guard data.count >= TxdrProtocol.videoMetaSize else { return nil }
        self.frameId = data.readLE(UInt32.self, at: 0)
        self.width = data.readLE(UInt16.self, at: 4)
        self.height = data.readLE(UInt16.self, at: 6)
        self.codec = TxdrVideoCodec(rawValue: data[data.startIndex + 8]) ?? .hevc10Bit
        self.chromaMode = TxdrChromaMode(rawValue: data[data.startIndex + 9]) ?? .yuv420
        self.colorSpace = TxdrColorSpace(rawValue: data[data.startIndex + 10]) ?? .displayP3Sdr
        self.flags = TxdrVideoFlags(rawValue: data[data.startIndex + 11])
        self.captureUs = data.readLE(UInt32.self, at: 12)
        self.convertUs = data.readLE(UInt32.self, at: 16)
        self.encodeUs = data.readLE(UInt32.self, at: 20)
        self.captureQpcUs = data.readLE(UInt64.self, at: 24)
        self.sendQpcUs = data.readLE(UInt64.self, at: 32)
        self.bitrateKbps = data.readLE(UInt32.self, at: 40)
    }
}

struct TxdrAudioMeta {
    var sampleRate: UInt32
    var channels: UInt16
    var bitsPerSample: UInt16
    var codec: UInt8
    var flags: UInt8
    var frameSamples: UInt16
    var sequence: UInt32

    init?(data: Data) {
        guard data.count >= TxdrProtocol.audioMetaSize else { return nil }
        self.sampleRate = data.readLE(UInt32.self, at: 0)
        self.channels = data.readLE(UInt16.self, at: 4)
        self.bitsPerSample = data.readLE(UInt16.self, at: 6)
        self.codec = data[data.startIndex + 8]
        self.flags = data[data.startIndex + 9]
        self.frameSamples = data.readLE(UInt16.self, at: 10)
        self.sequence = data.readLE(UInt32.self, at: 12)
    }
}

struct TxdrPenEvent {
    var normX: Float
    var normY: Float
    var pressure: Float
    var tiltXDeg: Float
    var tiltYDeg: Float
    var rollDeg: Float
    var hoverZ: Float
    var state: UInt16
    var buttons: UInt16
    var actionCode: UInt32
    /// PenEventPayload.reserved metadata: modifier bits, ZBrush pressure bits 8–16, global pressure bits 17–25.
    var modifiers: UInt32 = 0

    func encode() -> Data {
        var d = Data(capacity: TxdrProtocol.penEventSize)
        d.appendLE(normX.bitPattern)
        d.appendLE(normY.bitPattern)
        d.appendLE(pressure.bitPattern)
        d.appendLE(tiltXDeg.bitPattern)
        d.appendLE(tiltYDeg.bitPattern)
        d.appendLE(rollDeg.bitPattern)
        d.appendLE(hoverZ.bitPattern)
        d.appendLE(state)
        d.appendLE(buttons)
        d.appendLE(actionCode)
        d.appendLE(modifiers)
        return d
    }
}

enum TxdrPenModifierFlags {
    static let control: UInt32 = 1 << 0
    static let zBrushMaskEnabled: UInt32 = 1 << 1
    static let zBrushPressureRange: ClosedRange<Int> = 50...300
    static let defaultZBrushPressurePercent = 100
    static let zBrushPressureShift = 8
    static let zBrushPressureMask: UInt32 = 0x0001FF00
    static let globalPressureRange: ClosedRange<Int> = 50...300
    static let defaultGlobalPressurePercent = 100
    static let globalPressureShift = 17
    static let globalPressureMask: UInt32 = 0x03FE0000

    static func pressurePercent(_ percent: Int, combinedWith flags: UInt32 = 0) -> UInt32 {
        let bounded = min(max(percent, zBrushPressureRange.lowerBound), zBrushPressureRange.upperBound)
        let pressureBits = UInt32(bounded) << zBrushPressureShift
        return (flags & ~zBrushPressureMask) | (pressureBits & zBrushPressureMask)
    }

    static func globalPressurePercent(_ percent: Int, combinedWith flags: UInt32 = 0) -> UInt32 {
        let bounded = min(max(percent, globalPressureRange.lowerBound), globalPressureRange.upperBound)
        let pressureBits = UInt32(bounded) << globalPressureShift
        return (flags & ~globalPressureMask) | (pressureBits & globalPressureMask)
    }
}

struct TxdrMouseEvent: Equatable {
    var x: Float
    var y: Float
    var buttons: UInt8

    func encode() -> Data {
        var data = Data(capacity: 9)
        data.appendLE(x.bitPattern)
        data.appendLE(y.bitPattern)
        data.append(buttons)
        return data
    }
}

struct TxdrHostCursor: Equatable {
    static let size = 13
    var sequence: UInt32
    var x: Float
    var y: Float
    var shape: UInt8

    init?(data: Data) {
        guard data.count == Self.size else { return nil }
        sequence = data.readLE(UInt32.self, at: 0)
        x = Float(bitPattern: data.readLE(UInt32.self, at: 4))
        y = Float(bitPattern: data.readLE(UInt32.self, at: 8))
        shape = data[data.startIndex + 12]
        guard x.isFinite, y.isFinite, (0...1).contains(x), (0...1).contains(y), shape <= 10 else { return nil }
    }
}

struct TxdrHostCursorImage {
    static let headerSize = 16
    static let maxPayloadSize = 60 * 1024 - TxdrProtocol.headerSize
    let imageID: UInt32
    let width, height, hotspotX, hotspotY, desktopWidth, desktopHeight: UInt16
    let png: Data

    init?(data: Data) {
        guard data.count > Self.headerSize, data.count <= Self.maxPayloadSize else { return nil }
        imageID = data.readLE(UInt32.self, at: 0)
        width = data.readLE(UInt16.self, at: 4)
        height = data.readLE(UInt16.self, at: 6)
        hotspotX = data.readLE(UInt16.self, at: 8)
        hotspotY = data.readLE(UInt16.self, at: 10)
        desktopWidth = data.readLE(UInt16.self, at: 12)
        desktopHeight = data.readLE(UInt16.self, at: 14)
        guard imageID != 0, (1...256).contains(width), (1...256).contains(height),
              hotspotX < width, hotspotY < height, desktopWidth > 1, desktopHeight > 1 else { return nil }
        let bytes = data.dropFirst(Self.headerSize)
        guard bytes.starts(with: [137, 80, 78, 71, 13, 10, 26, 10]) else { return nil }
        png = Data(bytes)
    }
}

struct TxdrHostCursorPosition {
    static let size = 16
    let sequence: UInt32
    let x, y: Float
    let imageID: UInt32

    init?(data: Data) {
        guard data.count == Self.size else { return nil }
        sequence = data.readLE(UInt32.self, at: 0)
        x = Float(bitPattern: data.readLE(UInt32.self, at: 4))
        y = Float(bitPattern: data.readLE(UInt32.self, at: 8))
        imageID = data.readLE(UInt32.self, at: 12)
        guard x.isFinite, y.isFinite, (0...1).contains(x), (0...1).contains(y) else { return nil }
    }
}

struct TxdrTouchPoint {
    var pointerId: UInt32
    var state: UInt16
    var normX: Float
    var normY: Float
    var radiusX: Float
    var radiusY: Float
    var pressure: Float

    func encode(into d: inout Data) {
        d.appendLE(pointerId)
        d.appendLE(state)
        d.appendLE(UInt16(0))
        d.appendLE(normX.bitPattern)
        d.appendLE(normY.bitPattern)
        d.appendLE(radiusX.bitPattern)
        d.appendLE(radiusY.bitPattern)
        d.appendLE(pressure.bitPattern)
    }
}

struct TxdrClientStats {
    var fps: Float
    var decodeUs: UInt32
    var renderUs: UInt32
    var transferUs: UInt32
    var droppedFrames: UInt32
    var decoderIsHw: UInt8
    var thermalState: UInt8
    var outputFlags: UInt16
    var outputWidth: UInt16
    var outputHeight: UInt16
    var vsyncHz: Float
    var decodedFps: Float
    var submittedFps: Float
    var lowPowerMode: Bool
    var queueWaitUs: UInt32

    func encode() -> Data {
        var d = Data(capacity: TxdrProtocol.clientStatsSize)
        d.appendLE(fps.bitPattern)
        d.appendLE(decodeUs)
        d.appendLE(renderUs)
        d.appendLE(transferUs)
        d.appendLE(droppedFrames)
        d.append(decoderIsHw)
        d.append(thermalState)
        d.appendLE(outputFlags)
        d.appendLE(outputWidth)
        d.appendLE(outputHeight)
        d.appendLE(vsyncHz.bitPattern)
        d.appendLE(decodedFps.bitPattern)
        d.appendLE(submittedFps.bitPattern)
        d.append(lowPowerMode ? 1 : 0)
        d.appendLE(queueWaitUs)
        return d
    }
}

enum MonotonicClock {
    private static var timebase: mach_timebase_info_data_t = {
        var info = mach_timebase_info_data_t()
        mach_timebase_info(&info)
        return info
    }()

    static func nowMicros() -> UInt64 {
        let ticks = mach_absolute_time()
        let nanos = (ticks &* UInt64(timebase.numer)) / UInt64(timebase.denom)
        return nanos / 1000
    }
}

extension Data {
    func readLE<T: FixedWidthInteger>(_ type: T.Type, at offset: Int) -> T {
        let idx = self.startIndex + offset
        var value: T = 0
        _ = Swift.withUnsafeMutableBytes(of: &value) { dst in
            self.copyBytes(to: dst, from: idx..<(idx + MemoryLayout<T>.size))
        }
        return T(littleEndian: value)
    }

    mutating func appendLE<T: FixedWidthInteger>(_ value: T) {
        var le = value.littleEndian
        Swift.withUnsafeBytes(of: &le) { self.append(contentsOf: $0) }
    }
}

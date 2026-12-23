import Foundation

/// Mirrors protocol/tetherxdr_protocol.h (little-endian, packed binary layout).
enum TxdrProtocol {
    static let magic: UInt32 = 0x52445854 // "TXDR"
    static let version: UInt16 = 0x0001
    static let defaultTcpPort: UInt16 = 27420
    static let defaultUdpPort: UInt16 = 27421
    static let wirelessTcpPort: UInt16 = 27421
    static let relayTcpPort: UInt16 = 27422
    static let wiredPortRendezvousPort: UInt16 = 27423
    static let wiredPortRendezvousQuery = Data([0x54, 0x58, 0x44, 0x52, 0x50, 0x4f, 0x52, 0x54, 0x01]) // TXDRPORT v1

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
    case audioPreference = 0x0021 // 0/1: client opt-in, or host effective state.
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
    case inputMouseRelative = 0x003B
    case inputMouseMode = 0x003C
    case inputMouseRecenter = 0x003E
    case mouseRecenterStatus = 0x003F
    case inputMouseWheel = 0x003D
    case cursorPresentation = 0x0041
    case clientStats  = 0x0040
    case setupStatus = 0x0052
    case clientBackground = 0x0053
    case hostDisconnectReq = 0x0054
    case hostDisconnectAck = 0x0055
    case wirelessProfile = 0x0056
    case wirelessPairingReq = 0x0057
    case wirelessPairingInfo = 0x0058
    case desktopCapturePaused = 0x0059
    case wiredBitrate = 0x005A
    case displayState = 0x0050
    case linkDiagnostics = 0x0051
}

enum TxdrDesktopCaptureState: UInt8 {
    case restored = 0
    case paused = 1

    init?(payload: Data) {
        guard payload.count == 1, let state = payload.first else { return nil }
        self.init(rawValue: state)
    }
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
    var supportsMouseButtonOnly: Bool
    var supportsPCMAudioPreference: Bool
    var supportsMouseSideButtons: Bool
    var supportsMouseRelative: Bool
    var supportsCursorPresentation: Bool
    var supportsMouseMode: Bool
    var supportsMouseRecenter: Bool
    var supportsWiredBitrate: Bool
    var targetBitrateKbps: UInt32
    var hostTimeUs: UInt64

    init?(data: Data, headerFlags: UInt32 = 0) {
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
        self.supportsMouseButtonOnly = features & 32 != 0
        self.supportsPCMAudioPreference = features & 64 != 0
        self.supportsMouseSideButtons = features & 128 != 0
        self.supportsMouseRelative = headerFlags & 1 != 0
        self.supportsCursorPresentation = headerFlags & 8 != 0
        self.supportsMouseMode = headerFlags & 2 != 0
        self.supportsMouseRecenter = headerFlags & 4 != 0
        self.supportsWiredBitrate = headerFlags & 0x8000_0000 != 0
        self.targetBitrateKbps = data.readLE(UInt32.self, at: 12)
        self.hostTimeUs = data.readLE(UInt64.self, at: 16)
    }
}

enum TxdrWebRTCAdaptationState: UInt8 {
    case probing = 1, stable, congestion, recovering, stale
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
    var adaptationState: TxdrWebRTCAdaptationState?
    var adaptiveSendFPS: UInt8?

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
        if data.count >= 48 {
            adaptationState = TxdrWebRTCAdaptationState(rawValue: data[data.startIndex + 44])
            let sendFPS = data[data.startIndex + 45]
            adaptiveSendFPS = sendFPS > 0 ? sendFPS : nil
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

enum PCMAudioPreference {
    static let key = "TetherXDR.lowLatencyPCMAudio"
    static func load(from defaults: UserDefaults = .standard) -> Bool { defaults.bool(forKey: key) }
    static func encode(_ enabled: Bool) -> Data { Data([enabled ? 1 : 0]) }
    static func decode(_ payload: Data) -> Bool? {
        guard payload.count == 1, let value = payload.first, value <= 1 else { return nil }
        return value == 1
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

struct TxdrMouseDelta: Equatable {
    let dx: Int16
    let dy: Int16

    func encode() -> Data {
        var data = Data(capacity: 4)
        data.appendLE(dx)
        data.appendLE(dy)
        return data
    }
}

struct TxdrMouseMode {
    let enabled: Bool
    func encode() -> Data { Data([enabled ? 1 : 0]) }
}

struct TxdrMouseWheel {
    let delta: Int16
    func encode() -> Data {
        var data = Data(capacity: 2)
        data.appendLE(delta)
        return data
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

struct TxdrWebRTCNetworkStats {
    var rttUs: UInt32
    var videoLossPpm: UInt32
    var receivedVideoKbps: UInt32
    var jitterBufferUs: UInt32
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

    func encode(webRTCNetwork: TxdrWebRTCNetworkStats? = nil) -> Data {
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
        if let webRTCNetwork {
            d.appendLE(webRTCNetwork.rttUs)
            d.appendLE(webRTCNetwork.videoLossPpm)
            d.appendLE(webRTCNetwork.receivedVideoKbps)
            d.appendLE(webRTCNetwork.jitterBufferUs)
        }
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

/// A zero value restores the host's configured bitrate.
enum TxdrWiredBitrate {
    static let range = 1...5000
    static let confirmationThreshold = 500
    static let preferenceKey = "TetherXDR.wiredBitrateMbps"

    static func requiresConfirmation(from: Int, to: Int) -> Bool {
        to > confirmationThreshold && to > from
    }

    static func load(from defaults: UserDefaults = .standard) -> Int {
        let value = defaults.integer(forKey: preferenceKey)
        return range.contains(value) ? value : 0
    }

    static func save(_ value: Int, to defaults: UserDefaults = .standard) {
        guard value == 0 || range.contains(value) else { return }
        defaults.set(value, forKey: preferenceKey)
    }

    static func encode(_ mbps: Int) -> Data? {
        guard (0...5000).contains(mbps) else { return nil }
        var data = Data()
        data.appendLE(UInt16(mbps))
        return data
    }

    static func decode(_ data: Data) -> Int? {
        guard data.count == 2 else { return nil }
        let mbps = Int(data.readLE(UInt16.self, at: 0))
        return mbps <= 5000 ? mbps : nil
    }
}

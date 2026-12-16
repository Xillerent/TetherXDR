import Foundation
import VideoToolbox
import CoreMedia
import CoreVideo

final class HevcStreamDecoder {
    private var formatDescription: CMVideoFormatDescription?
    private var session: VTDecompressionSession?
    private var vps: Data?
    private var sps: Data?
    private var pps: Data?
    private(set) var isHardwareAccelerated: Bool = true
    private(set) var lastDecodeUs: UInt32 = 0
    private var currentWidth: UInt16 = 0
    private var currentHeight: UInt16 = 0
    private var currentOutputPixelFormat: OSType?
    private var lastLoggedOutputPixelFormat: OSType?
    private var awaitingRandomAccess = false

    func reset() {
        if let s = session {
            VTDecompressionSessionWaitForAsynchronousFrames(s)
            VTDecompressionSessionInvalidate(s)
        }
        session = nil
        formatDescription = nil
        vps = nil
        sps = nil
        pps = nil
        currentOutputPixelFormat = nil
        lastLoggedOutputPixelFormat = nil
        awaitingRandomAccess = false
    }

    deinit {
        reset()
    }

    /// Accepts Annex-B HEVC bitstream and synchronously returns decoded IOSurface-backed CVPixelBuffer.
    func decodeAnnexB(
        _ annexB: Data,
        width: UInt16,
        height: UInt16,
        outputPixelFormat: OSType = kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange
    ) -> CVPixelBuffer? {
        let startUs = MonotonicClock.nowMicros()

        if width != currentWidth || height != currentHeight {
            reset()
            currentWidth = width
            currentHeight = height
        }

        let nalUnits = HEVCAnnexBParser.split(annexB)
        if nalUnits.isEmpty { return nil }

        var paramSetsUpdated = false
        var hasRandomAccess = false
        var sliceNals: [Data] = []
        sliceNals.reserveCapacity(nalUnits.count)

        for nal in nalUnits {
            guard !nal.isEmpty else { continue }
            let nalType = (nal[nal.startIndex] >> 1) & 0x3F
            if (16...23).contains(nalType) { hasRandomAccess = true }
            switch nalType {
            case 32: // VPS
                if vps != nal { vps = nal; paramSetsUpdated = true }
            case 33: // SPS
                if sps != nal { sps = nal; paramSetsUpdated = true }
            case 34: // PPS
                if pps != nal { pps = nal; paramSetsUpdated = true }
            case 39, 40: // Prefix/Suffix SEI
                break
            default:
                sliceNals.append(nal)
            }
        }

        if awaitingRandomAccess {
            guard hasRandomAccess else { return nil }
            awaitingRandomAccess = false
        }
        if paramSetsUpdated || session == nil || currentOutputPixelFormat != outputPixelFormat {
            guard recreateSessionIfReady(outputPixelFormat: outputPixelFormat) else { return nil }
        }

        guard !sliceNals.isEmpty, let vtSession = session, let fmtDesc = formatDescription else {
            return nil
        }

        // Convert Annex-B slice NALs to AVCC/HVCC 4-byte big-endian length-prefixed buffer
        var totalSize = 0
        for nal in sliceNals { totalSize += 4 + nal.count }

        var blockBuffer: CMBlockBuffer?
        let allocStatus = CMBlockBufferCreateWithMemoryBlock(
            allocator: kCFAllocatorDefault,
            memoryBlock: nil,
            blockLength: totalSize,
            blockAllocator: kCFAllocatorDefault,
            customBlockSource: nil,
            offsetToData: 0,
            dataLength: totalSize,
            flags: 0,
            blockBufferOut: &blockBuffer
        )
        guard allocStatus == kCMBlockBufferNoErr, let blk = blockBuffer else { return nil }

        var writeOffset = 0
        for nal in sliceNals {
            var lenBE = UInt32(nal.count).bigEndian
            withUnsafeBytes(of: &lenBE) { raw in
                _ = CMBlockBufferReplaceDataBytes(with: raw.baseAddress!, blockBuffer: blk, offsetIntoDestination: writeOffset, dataLength: 4)
            }
            writeOffset += 4
            nal.withUnsafeBytes { raw in
                if let base = raw.baseAddress {
                    _ = CMBlockBufferReplaceDataBytes(with: base, blockBuffer: blk, offsetIntoDestination: writeOffset, dataLength: nal.count)
                }
            }
            writeOffset += nal.count
        }

        var sampleBuffer: CMSampleBuffer?
        var sampleSize = totalSize
        var timing = CMSampleTimingInfo(
            duration: CMTime(value: 1, timescale: 120),
            presentationTimeStamp: CMTime(value: Int64(startUs), timescale: 1_000_000),
            decodeTimeStamp: .invalid
        )
        let sbStatus = CMSampleBufferCreateReady(
            allocator: kCFAllocatorDefault,
            dataBuffer: blk,
            formatDescription: fmtDesc,
            sampleCount: 1,
            sampleTimingEntryCount: 1,
            sampleTimingArray: &timing,
            sampleSizeEntryCount: 1,
            sampleSizeArray: &sampleSize,
            sampleBufferOut: &sampleBuffer
        )
        guard sbStatus == noErr, let sb = sampleBuffer else { return nil }

        var outputPixelBuffer: CVPixelBuffer?
        var receivedPixelFormat: OSType?
        var infoFlags = VTDecodeInfoFlags()
        let decodeFlags: VTDecodeFrameFlags = [] // Synchronous low-latency single-frame decode

        let decodeStatus = VTDecompressionSessionDecodeFrame(
            vtSession,
            sampleBuffer: sb,
            flags: decodeFlags,
            infoFlagsOut: &infoFlags
        ) { status, _, imageBuffer, _, _ in
            if status == noErr, let img = imageBuffer {
                let received = CVPixelBufferGetPixelFormatType(img)
                receivedPixelFormat = received
                if received == outputPixelFormat {
                    outputPixelBuffer = img
                }
            }
        }

        if decodeStatus != noErr {
            if let failed = session { VTDecompressionSessionInvalidate(failed) }
            session = nil
            formatDescription = nil
            awaitingRandomAccess = true
            return nil
        }

        if let pixelBuffer = outputPixelBuffer {
            logOutputFormatIfNeeded(pixelBuffer)
        } else if let receivedPixelFormat, receivedPixelFormat != outputPixelFormat {
            logPixelFormatMismatchIfNeeded(expected: outputPixelFormat, actual: receivedPixelFormat)
        }

        lastDecodeUs = UInt32(min(UInt64(UInt32.max), MonotonicClock.nowMicros() &- startUs))
        return outputPixelBuffer
    }

    private func recreateSessionIfReady(outputPixelFormat: OSType) -> Bool {
        guard let vps = vps, let sps = sps, let pps = pps else { return false }

        if let s = session {
            VTDecompressionSessionInvalidate(s)
            session = nil
        }
        formatDescription = nil

        var newDesc: CMVideoFormatDescription?
        let status: OSStatus = vps.withUnsafeBytes { vpsPtr in
            sps.withUnsafeBytes { spsPtr in
                pps.withUnsafeBytes { ppsPtr in
                    guard let v = vpsPtr.bindMemory(to: UInt8.self).baseAddress,
                          let s = spsPtr.bindMemory(to: UInt8.self).baseAddress,
                          let p = ppsPtr.bindMemory(to: UInt8.self).baseAddress else {
                        return -1
                    }
                    let pointers: [UnsafePointer<UInt8>] = [v, s, p]
                    let sizes: [Int] = [vps.count, sps.count, pps.count]
                    return CMVideoFormatDescriptionCreateFromHEVCParameterSets(
                        allocator: kCFAllocatorDefault,
                        parameterSetCount: 3,
                        parameterSetPointers: pointers,
                        parameterSetSizes: sizes,
                        nalUnitHeaderLength: 4,
                        extensions: nil,
                        formatDescriptionOut: &newDesc
                    )
                }
            }
        }

        guard status == noErr, let desc = newDesc else { return false }
        formatDescription = desc

        let decoderSpec: [CFString: Any] = [
            kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder: true
        ]
        let destAttrs: [CFString: Any] = [
            kCVPixelBufferPixelFormatTypeKey: NSNumber(value: outputPixelFormat),
            kCVPixelBufferMetalCompatibilityKey: true,
            kCVPixelBufferIOSurfacePropertiesKey: [:] as CFDictionary
        ]

        var newSession: VTDecompressionSession?
        let sStatus = VTDecompressionSessionCreate(
            allocator: kCFAllocatorDefault,
            formatDescription: desc,
            decoderSpecification: decoderSpec as CFDictionary,
            imageBufferAttributes: destAttrs as CFDictionary,
            outputCallback: nil,
            decompressionSessionOut: &newSession
        )
        guard sStatus == noErr, let created = newSession else {
            NSLog("[TetherXDR] VT session creation failed: status=%d requestedPixelFormat=%@", sStatus, Self.pixelFormatLabel(outputPixelFormat))
            return false
        }

        VTSessionSetProperty(created, key: kVTDecompressionPropertyKey_RealTime, value: kCFBooleanTrue)
        VTSessionSetProperty(created, key: kVTDecompressionPropertyKey_MaximizePowerEfficiency, value: kCFBooleanFalse)

        var usingHW: CFBoolean?
        if VTSessionCopyProperty(created, key: kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder, allocator: kCFAllocatorDefault, valueOut: &usingHW) == noErr,
           let hwBool = usingHW {
            isHardwareAccelerated = CFBooleanGetValue(hwBool)
        } else {
            isHardwareAccelerated = true
        }

        session = created
        currentOutputPixelFormat = outputPixelFormat
        return true
    }

    private func logOutputFormatIfNeeded(_ pixelBuffer: CVPixelBuffer) {
        let pixelFormat = CVPixelBufferGetPixelFormatType(pixelBuffer)
        guard lastLoggedOutputPixelFormat != pixelFormat else { return }
        lastLoggedOutputPixelFormat = pixelFormat

        let planeCount = CVPixelBufferGetPlaneCount(pixelBuffer)
        var planeDetails: [String] = []
        if planeCount > 0 {
            for plane in 0..<planeCount {
                planeDetails.append("\(CVPixelBufferGetWidthOfPlane(pixelBuffer, plane))x\(CVPixelBufferGetHeightOfPlane(pixelBuffer, plane)) stride=\(CVPixelBufferGetBytesPerRowOfPlane(pixelBuffer, plane))")
            }
        }
        NSLog("[TetherXDR] VT output pixelFormat=%@ planar=%d planes=%d %@",
              Self.pixelFormatLabel(pixelFormat), CVPixelBufferIsPlanar(pixelBuffer) ? 1 : 0,
              planeCount, planeDetails.joined(separator: "; "))
    }

    private func logPixelFormatMismatchIfNeeded(expected: OSType, actual: OSType) {
        guard lastLoggedOutputPixelFormat != actual else { return }
        lastLoggedOutputPixelFormat = actual
        NSLog("[TetherXDR] VT output pixel format mismatch: expected %@, got %@",
              Self.pixelFormatLabel(expected), Self.pixelFormatLabel(actual))
    }

    private static func pixelFormatLabel(_ format: OSType) -> String {
        let bytes = (0..<4).map { shift in UInt8((format >> UInt32((3 - shift) * 8)) & 0xff) }
        let fourCC = String(bytes: bytes, encoding: .ascii) ?? "????"
        return String(format: "%@ (0x%08X)", fourCC, format)
    }

}

/// Coordinates single-stream HEVC Main10 and Dual-Stream Hardware 4:4:4 frame pairing.
final class DualVideoDecoderCoordinator {
    private let baseDecoder = HevcStreamDecoder()
    private let chromaDecoder = HevcStreamDecoder()
    // The caller serializes packets. Only the paired base layer may run in parallel
    // with chroma, and its lane owns the base VideoToolbox session and frame pairs.
    private let baseQueue = DispatchQueue(label: "com.tetherxdr.decode.base", qos: .userInteractive)

    private var framePairer = DualStreamFramePairer<CVPixelBuffer, TxdrVideoFrameMeta>()

    var isHardwareAccelerated: Bool {
        baseQueue.sync { baseDecoder.isHardwareAccelerated } && chromaDecoder.isHardwareAccelerated
    }

    func reset() {
        baseQueue.sync {
            baseDecoder.reset()
            framePairer.reset()
        }
        chromaDecoder.reset()
    }

    func processVideoPacket(
        meta: TxdrVideoFrameMeta,
        payload: Data,
        completion: @escaping () -> Void,
        onReady: (_ base: CVPixelBuffer, _ chroma: CVPixelBuffer?, _ meta: TxdrVideoFrameMeta, _ decodeUs: UInt32) -> Void
    ) {
        guard meta.codec == .hevc8Bit || meta.codec == .hevc10Bit,
              meta.width > 0, meta.height > 0 else { completion(); return }
        let outputPixelFormat = decodedPixelFormat(for: meta)
        if meta.chromaMode == .dualHw444BaseY && !meta.flags.contains(.pairEnd) {
            baseQueue.async {
                defer { completion() }
                if let decoded = self.baseDecoder.decodeAnnexB(payload, width: meta.width, height: meta.height,
                                                                 outputPixelFormat: outputPixelFormat) {
                    self.framePairer.storeBase(frameId: meta.frameId, frame: decoded, metadata: meta)
                }
            }
            return
        }

        defer { completion() }
        if meta.chromaMode == .dualHw444ChromaUV {
            let chroma = chromaDecoder.decodeAnnexB(payload, width: meta.width, height: meta.height,
                                                    outputPixelFormat: outputPixelFormat)
            if let chroma {
                let result = baseQueue.sync {
                    (framePairer.takePair(frameId: meta.frameId, chroma: chroma), baseDecoder.lastDecodeUs)
                }
                if let pair = result.0 {
                    onReady(pair.base, pair.chroma, pair.metadata, max(result.1, chromaDecoder.lastDecodeUs))
                }
            }
        } else {
            let result = baseQueue.sync {
                let buffer = baseDecoder.decodeAnnexB(payload, width: meta.width, height: meta.height,
                                                       outputPixelFormat: outputPixelFormat)
                if meta.chromaMode == .dualHw444BaseY { framePairer.reset() }
                return (buffer, baseDecoder.lastDecodeUs)
            }
            if let buffer = result.0 { onReady(buffer, nil, meta, result.1) }
        }
    }

    private func decodedPixelFormat(for meta: TxdrVideoFrameMeta) -> OSType {
        if meta.codec == .hevc8Bit {
            return meta.flags.contains(.fullRange)
                ? kCVPixelFormatType_420YpCbCr8BiPlanarFullRange
                : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange
        }
        return meta.flags.contains(.fullRange)
            ? kCVPixelFormatType_420YpCbCr10BiPlanarFullRange
            : kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange
    }
}

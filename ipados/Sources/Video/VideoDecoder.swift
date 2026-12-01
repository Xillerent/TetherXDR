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
    }

    deinit {
        reset()
    }

    /// Accepts Annex-B HEVC bitstream and synchronously returns decoded IOSurface-backed CVPixelBuffer.
    func decodeAnnexB(_ annexB: Data, width: UInt16, height: UInt16) -> CVPixelBuffer? {
        let startUs = MonotonicClock.nowMicros()

        if width != currentWidth || height != currentHeight {
            reset()
            currentWidth = width
            currentHeight = height
        }

        let nalUnits = HEVCAnnexBParser.split(annexB)
        if nalUnits.isEmpty { return nil }

        var paramSetsUpdated = false
        var sliceNals: [Data] = []
        sliceNals.reserveCapacity(nalUnits.count)

        for nal in nalUnits {
            guard !nal.isEmpty else { continue }
            let nalType = (nal[nal.startIndex] >> 1) & 0x3F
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

        if paramSetsUpdated || session == nil {
            guard recreateSessionIfReady() else { return nil }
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
        var infoFlags = VTDecodeInfoFlags()
        let decodeFlags: VTDecodeFrameFlags = [] // Synchronous low-latency single-frame decode

        let decodeStatus = VTDecompressionSessionDecodeFrame(
            vtSession,
            sampleBuffer: sb,
            flags: decodeFlags,
            infoFlagsOut: &infoFlags
        ) { status, _, imageBuffer, _, _ in
            if status == noErr, let img = imageBuffer {
                outputPixelBuffer = img
            }
        }

        if decodeStatus != noErr {
            return nil
        }

        lastDecodeUs = UInt32(min(UInt64(UInt32.max), MonotonicClock.nowMicros() &- startUs))
        return outputPixelBuffer
    }

    private func recreateSessionIfReady() -> Bool {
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
        guard sStatus == noErr, let created = newSession else { return false }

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
        return true
    }

}

/// Coordinates single-stream HEVC Main10 and Dual-Stream Hardware 4:4:4 frame pairing.
final class DualVideoDecoderCoordinator {
    private let baseDecoder = HevcStreamDecoder()
    private let chromaDecoder = HevcStreamDecoder()

    private var framePairer = DualStreamFramePairer<CVPixelBuffer, TxdrVideoFrameMeta>()

    var isHardwareAccelerated: Bool {
        baseDecoder.isHardwareAccelerated && chromaDecoder.isHardwareAccelerated
    }

    func reset() {
        baseDecoder.reset()
        chromaDecoder.reset()
        framePairer.reset()
    }

    func processVideoPacket(
        meta: TxdrVideoFrameMeta,
        payload: Data,
        onReady: (_ base: CVPixelBuffer, _ chroma: CVPixelBuffer?, _ meta: TxdrVideoFrameMeta, _ decodeUs: UInt32) -> Void
    ) {
        switch meta.chromaMode {
        case .yuv420, .singleStream444:
            if let buf = baseDecoder.decodeAnnexB(payload, width: meta.width, height: meta.height) {
                onReady(buf, nil, meta, baseDecoder.lastDecodeUs)
            }

        case .dualHw444BaseY:
            if let buf = baseDecoder.decodeAnnexB(payload, width: meta.width, height: meta.height) {
                if meta.flags.contains(.pairEnd) {
                    onReady(buf, nil, meta, baseDecoder.lastDecodeUs)
                    framePairer.reset()
                } else {
                    framePairer.storeBase(frameId: meta.frameId, frame: buf, metadata: meta)
                }
            }

        case .dualHw444ChromaUV:
            if let chromaBuf = chromaDecoder.decodeAnnexB(payload, width: meta.width, height: meta.height) {
                if let pair = framePairer.takePair(frameId: meta.frameId, chroma: chromaBuf) {
                    let combinedDecodeUs = max(baseDecoder.lastDecodeUs, chromaDecoder.lastDecodeUs)
                    onReady(pair.base, pair.chroma, pair.metadata, combinedDecodeUs)
                }
            }
        }
    }
}

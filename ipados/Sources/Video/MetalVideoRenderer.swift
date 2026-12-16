import Foundation
import Metal
import QuartzCore
import CoreVideo
import UIKit

final class MetalVideoRenderer {
    struct RenderUniforms {
        var colorSpace: UInt32 = 1
        var chromaMode: UInt32 = 0
        var fullRange: UInt32 = 0
        var oledBlack: UInt32 = 0
        var edrHeadroom: Float = 1.0
        var sdrWhiteNits: Float = 203.0
        var pixelShift: SIMD2<Float> = .zero
    }

    let device: MTLDevice
    private let commandQueue: MTLCommandQueue
    private let pipelineState: MTLRenderPipelineState
    private var textureCache: CVMetalTextureCache?
    private weak var metalLayer: CAMetalLayer?

    private let frameLock = NSLock()
    private var inFlightGenerations = Set<UInt64>()
    private var inFlightRevisions: [UInt64: UInt64] = [:]
    private struct FrameSnapshot {
        let generation: UInt64
        let base: CVPixelBuffer?
        let chroma: CVPixelBuffer?
        let colorSpace: TxdrColorSpace
        let chromaMode: TxdrChromaMode
        let fullRange: Bool
        let decodeReadyTime: CFTimeInterval
    }
    private var pendingSnapshots: [UInt64: FrameSnapshot] = [:]
    private var inFlightSnapshots: [UInt64: FrameSnapshot] = [:]
    private var latestBaseBuffer: CVPixelBuffer?
    private var latestChromaBuffer: CVPixelBuffer?
    private var latestColorSpace: TxdrColorSpace = .displayP3Sdr
    private var latestChromaMode: TxdrChromaMode = .yuv420
    private var latestFullRange: Bool = false
    private var renderSubmissionGate = RenderSubmissionGate()
    private var lastLoggedTextureFailure: String?
    private var oledBlackMode: Bool = false
    private var oledPixelShiftEnabled: Bool = false
    private var shiftCounter: UInt64 = 0

    // Telemetry callback (render duration us)
    var onFramePresented: ((UInt32, UInt16, UInt16, UInt16) -> Void)?
    /// Elapsed microseconds from decode-ready capture in `submitFrame` to the
    /// beginning of the vsync render attempt, delivered only after commit.
    var onFrameSubmitted: ((UInt32) -> Void)?

    init?() {
        guard let dev = MTLCreateSystemDefaultDevice(),
              let queue = dev.makeCommandQueue(),
              let library = dev.makeDefaultLibrary(),
              let vFunc = library.makeFunction(name: "fullscreenVertex"),
              let fFunc = library.makeFunction(name: "videoFragment") else {
            return nil
        }

        self.device = dev
        self.commandQueue = queue

        let desc = MTLRenderPipelineDescriptor()
        desc.vertexFunction = vFunc
        desc.fragmentFunction = fFunc
        desc.colorAttachments[0].pixelFormat = .rgba16Float

        guard let pso = try? dev.makeRenderPipelineState(descriptor: desc) else {
            return nil
        }
        self.pipelineState = pso

        var cache: CVMetalTextureCache?
        CVMetalTextureCacheCreate(kCFAllocatorDefault, nil, dev, nil, &cache)
        self.textureCache = cache
    }

    func attach(to layer: CAMetalLayer) {
        self.metalLayer = layer
        layer.device = device
        layer.pixelFormat = .rgba16Float
        layer.framebufferOnly = true
        layer.presentsWithTransaction = false
        // Three drawables tolerate a brief ~16 ms acquisition/presentation stall
        // without starving the next 8.33 ms 120 Hz content update.
        layer.maximumDrawableCount = 3
        layer.wantsExtendedDynamicRangeContent = true
        if let cs = CGColorSpace(name: CGColorSpace.extendedLinearDisplayP3) {
            layer.colorspace = cs
        }
    }

    func updateDrawableSize(bounds: CGRect, scale: CGFloat) {
        guard let layer = metalLayer else { return }
        layer.contentsScale = scale
        let targetW = max(1, Int((bounds.width * scale).rounded()))
        let targetH = max(1, Int((bounds.height * scale).rounded()))
        if Int(layer.drawableSize.width) != targetW || Int(layer.drawableSize.height) != targetH {
            layer.drawableSize = CGSize(width: targetW, height: targetH)
        }
    }

    func setOledBlack(_ enabled: Bool) {
        frameLock.lock()
        guard oledBlackMode != enabled else {
            frameLock.unlock()
            return
        }
        oledBlackMode = enabled
        if enabled {
            latestBaseBuffer = nil
            latestChromaBuffer = nil
        }
        let queued = renderSubmissionGate.markPending(invalidatesInFlight: true)
        pendingSnapshots.removeAll()
        pendingSnapshots[queued.generation] = FrameSnapshot(
            generation: queued.generation, base: latestBaseBuffer, chroma: latestChromaBuffer,
            colorSpace: latestColorSpace, chromaMode: latestChromaMode,
            fullRange: latestFullRange, decodeReadyTime: CACurrentMediaTime())
        frameLock.unlock()
    }

    func reset() {
        frameLock.lock()
        latestBaseBuffer = nil
        latestChromaBuffer = nil
        pendingSnapshots.removeAll()
        renderSubmissionGate.reset()
        frameLock.unlock()
        if let textureCache { CVMetalTextureCacheFlush(textureCache, 0) }
    }

    func setOledPixelShift(_ enabled: Bool) {
        frameLock.lock()
        oledPixelShiftEnabled = enabled
        frameLock.unlock()
    }

    func submitFrame(
        baseBuffer: CVPixelBuffer,
        chromaBuffer: CVPixelBuffer?,
        colorSpace: TxdrColorSpace,
        chromaMode: TxdrChromaMode,
        fullRange: Bool
    ) {
        frameLock.lock()
        guard !oledBlackMode else { frameLock.unlock(); return }
        latestBaseBuffer = baseBuffer
        latestChromaBuffer = chromaBuffer
        latestColorSpace = colorSpace
        latestChromaMode = chromaMode
        latestFullRange = fullRange
        let queued = renderSubmissionGate.markPending()
        if let dropped = queued.dropped { pendingSnapshots.removeValue(forKey: dropped) }
        pendingSnapshots[queued.generation] = FrameSnapshot(
            generation: queued.generation, base: baseBuffer, chroma: chromaBuffer,
            colorSpace: colorSpace, chromaMode: chromaMode, fullRange: fullRange,
            decodeReadyTime: CACurrentMediaTime())
        frameLock.unlock()
    }

    func renderOnVSync(screen: UIScreen?, drawable displayLinkDrawable: CAMetalDrawable? = nil) {
        guard let layer = metalLayer, let cache = textureCache else { return }

        frameLock.lock()
        let generation = renderSubmissionGate.pendingGeneration
        let snapshot = generation.flatMap { pendingSnapshots[$0] }
        // Keep at most one command buffer owning a decoded buffer at a time;
        // together with the two queued snapshots this bounds retained frames.
        let shouldRender = generation.map { !inFlightGenerations.contains($0) } ?? false
        let presentationRevision = renderSubmissionGate.presentationRevision
        let baseBuf = snapshot?.base
        let chromaBuf = snapshot?.chroma
        let cs = snapshot?.colorSpace ?? .displayP3Sdr
        let cm = snapshot?.chromaMode ?? .yuv420
        let fr = snapshot?.fullRange ?? false
        let isBlack = oledBlackMode
        let shiftOn = oledPixelShiftEnabled
        frameLock.unlock()

        guard shouldRender else { return }
        if !isBlack && baseBuf == nil { return }

        let renderStart = CACurrentMediaTime()

        autoreleasepool {
            // The wired Metal display link supplies a drawable with its update.
            // Acquiring it here can otherwise block a display-link callback.
            guard let drawable = displayLinkDrawable ?? layer.nextDrawable(),
                  let cmdBuf = commandQueue.makeCommandBuffer() else { return }

            var cvMetalTextures: [CVMetalTexture] = []

            let rpd = MTLRenderPassDescriptor()
            rpd.colorAttachments[0].texture = drawable.texture
            rpd.colorAttachments[0].loadAction = .clear
            rpd.colorAttachments[0].storeAction = .store
            rpd.colorAttachments[0].clearColor = MTLClearColor(red: 0, green: 0, blue: 0, alpha: 1)

            guard let enc = cmdBuf.makeRenderCommandEncoder(descriptor: rpd) else { return }
            enc.setRenderPipelineState(pipelineState)

            var uniforms = RenderUniforms()
            uniforms.colorSpace = UInt32(cs.rawValue)
            uniforms.chromaMode = (cm == .dualHw444BaseY || cm == .dualHw444ChromaUV) && chromaBuf != nil ? 1 : 0
            uniforms.fullRange = fr ? 1 : 0
            uniforms.oledBlack = isBlack ? 1 : 0
            uniforms.edrHeadroom = Float(screen?.currentEDRHeadroom ?? 1.0)
            uniforms.sdrWhiteNits = 203.0

            if shiftOn && !isBlack {
                shiftCounter &+= 1
                // Very slow 1-pixel subtle orbit every ~60 seconds to prevent static UI burn-in
                let phase = (shiftCounter / 7200) % 4
                let dx: Float = (phase == 1) ? (1.0 / 2420.0) : ((phase == 3) ? (-1.0 / 2420.0) : 0.0)
                let dy: Float = (phase == 2) ? (1.0 / 1668.0) : 0.0
                uniforms.pixelShift = SIMD2<Float>(dx, dy)
            }

            if !isBlack, let base = baseBuf {
                guard let y = makeTexture(from: base, planeIndex: 0, cache: cache),
                      let uv = makeTexture(from: base, planeIndex: 1, cache: cache) else {
                    enc.endEncoding()
                    if let generation { discardInvalidFrame(generation) }
                    return
                }
                cvMetalTextures.append(contentsOf: [y.cvTexture, uv.cvTexture])
                enc.setFragmentTexture(y.texture, index: 0)
                enc.setFragmentTexture(uv.texture, index: 1)
                if uniforms.chromaMode == 1, let cBuf = chromaBuf {
                    guard let chroma = makeTexture(from: cBuf, planeIndex: 0, cache: cache) else {
                        enc.endEncoding()
                        if let generation { discardInvalidFrame(generation) }
                        return
                    }
                    cvMetalTextures.append(chroma.cvTexture)
                    enc.setFragmentTexture(chroma.texture, index: 2)
                } else {
                    enc.setFragmentTexture(y.texture, index: 2)
                }
            }

            if !isBlack {
                enc.setFragmentBytes(&uniforms, length: MemoryLayout<RenderUniforms>.stride, index: 0)
                enc.drawPrimitives(type: .triangle, vertexStart: 0, vertexCount: 3)
            }
            enc.endEncoding()

            #if !targetEnvironment(simulator)
            if !isBlack {
                var presentedOutputFlags: UInt16 = 0
                let presentedWidth = baseBuf.map { UInt16(clamping: CVPixelBufferGetWidth($0)) } ?? 0
                let presentedHeight = baseBuf.map { UInt16(clamping: CVPixelBufferGetHeight($0)) } ?? 0
                if let base = baseBuf {
                    let pixelFormat = CVPixelBufferGetPixelFormatType(base)
                    if pixelFormat == kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange ||
                       pixelFormat == kCVPixelFormatType_420YpCbCr10BiPlanarFullRange {
                        presentedOutputFlags |= 1 << 0
                    }
                    if let primaries = CVBufferGetAttachment(base, kCVImageBufferColorPrimariesKey, nil)?.takeUnretainedValue() {
                        let p3 = cs == .displayP3Sdr && CFEqual(primaries, kCVImageBufferColorPrimaries_P3_D65)
                        let transfer = CVBufferGetAttachment(base, kCVImageBufferTransferFunctionKey, nil)?.takeUnretainedValue()
                        let bt2020Pq = cs == .bt2020PqHdr10 &&
                            CFEqual(primaries, kCVImageBufferColorPrimaries_ITU_R_2020) &&
                            transfer.map { CFEqual($0, kCVImageBufferTransferFunction_SMPTE_ST_2084_PQ) } == true
                        if p3 || bt2020Pq {
                            presentedOutputFlags |= 1 << 1
                        }
                    }
                    if cm == .dualHw444BaseY && chromaBuf != nil && uniforms.chromaMode == 1 {
                        presentedOutputFlags |= 1 << 2
                    }
                }
                drawable.addPresentedHandler { [weak self] presented in
                    guard presented.presentedTime >= renderStart else { return }
                    let us = min((presented.presentedTime - renderStart) * 1_000_000, Double(UInt32.max))
                    self?.onFramePresented?(UInt32(us), presentedOutputFlags, presentedWidth, presentedHeight)
                }
            }
            #endif
            cmdBuf.present(drawable)
            cmdBuf.addCompletedHandler { [weak self, cvMetalTextures] completedBuffer in
                _ = cvMetalTextures // Retain CoreVideo wrappers until GPU work completes.
                guard let self else { return }
                self.frameLock.lock()
                if let generation {
                    self.inFlightGenerations.remove(generation)
                    let retainedSnapshot = self.inFlightSnapshots.removeValue(forKey: generation)
                    let submittedRevision = self.inFlightRevisions.removeValue(forKey: generation)
                    let isCurrentEpoch = submittedRevision == self.renderSubmissionGate.presentationRevision
                    if completedBuffer.status == .completed, isCurrentEpoch {
                        self.renderSubmissionGate.didCompleteSuccessfully(generation: generation)
                        self.pendingSnapshots.removeValue(forKey: generation)
                    } else if completedBuffer.status != .completed, isCurrentEpoch,
                              let retainedSnapshot {
                        let retry = self.renderSubmissionGate.retry(generation: generation)
                        if let dropped = retry.droppedGeneration {
                            self.pendingSnapshots.removeValue(forKey: dropped)
                        }
                        if retry.accepted {
                            self.pendingSnapshots[generation] = retainedSnapshot
                        } else {
                            self.pendingSnapshots.removeValue(forKey: generation)
                        }
                    }
                }
                self.frameLock.unlock()

            }
            if let generation {
                frameLock.lock()
                // Decoded content may advance while drawable acquisition/encoding
                // runs. This immutable snapshot remains valid unless a reset/OLED
                // epoch changed or a newer generation was already submitted.
                guard renderSubmissionGate.canSubmit(generation: generation, snapshotRevision: presentationRevision) else {
                    renderSubmissionGate.discard(generation: generation)
                    pendingSnapshots.removeValue(forKey: generation)
                    frameLock.unlock()
                    return
                }
                guard !inFlightGenerations.contains(generation) else {
                    frameLock.unlock()
                    return
                }
                inFlightGenerations.insert(generation)
                inFlightRevisions[generation] = presentationRevision
                if let snapshot { inFlightSnapshots[generation] = snapshot }
                renderSubmissionGate.didSubmit(generation: generation)
                cmdBuf.commit()
                frameLock.unlock()
            } else {
                cmdBuf.commit()
            }
            if !isBlack, generation != nil {
                let elapsed = snapshot.map { max(0, (renderStart - $0.decodeReadyTime) * 1_000_000) } ?? 0
                onFrameSubmitted?(UInt32(clamping: Int(elapsed)))
            }
        }
    }

    private func discardInvalidFrame(_ generation: UInt64) {
        frameLock.lock()
        renderSubmissionGate.discard(generation: generation)
        pendingSnapshots.removeValue(forKey: generation)
        frameLock.unlock()
    }

    private func makeTexture(from pixelBuffer: CVPixelBuffer, planeIndex: Int, cache: CVMetalTextureCache) -> (texture: MTLTexture, cvTexture: CVMetalTexture)? {
        let pixelFormat = CVPixelBufferGetPixelFormatType(pixelBuffer)
        guard CVPixelBufferIsPlanar(pixelBuffer),
              CVPixelBufferGetPlaneCount(pixelBuffer) == 2,
              planeIndex == 0 || planeIndex == 1 else {
            logTextureFailure(pixelFormat: pixelFormat, reason: "expected two-plane YCbCr 4:2:0")
            return nil
        }
        let width = CVPixelBufferGetWidthOfPlane(pixelBuffer, planeIndex)
        let height = CVPixelBufferGetHeightOfPlane(pixelBuffer, planeIndex)
        guard width > 0, height > 0 else { return nil }

        let mtlFormat: MTLPixelFormat
        let is10Bit = (pixelFormat == kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange ||
                       pixelFormat == kCVPixelFormatType_420YpCbCr10BiPlanarFullRange)
        let is8Bit = (pixelFormat == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange ||
                      pixelFormat == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange)
        guard is10Bit || is8Bit else {
            logTextureFailure(pixelFormat: pixelFormat, reason: "unsupported pixel format for bi-planar Metal sampling")
            return nil
        }
        if planeIndex == 0 {
            mtlFormat = is10Bit ? .r16Unorm : .r8Unorm
        } else {
            mtlFormat = is10Bit ? .rg16Unorm : .rg8Unorm
        }

        var cvTex: CVMetalTexture?
        let status = CVMetalTextureCacheCreateTextureFromImage(
            kCFAllocatorDefault,
            cache,
            pixelBuffer,
            nil,
            mtlFormat,
            width,
            height,
            planeIndex,
            &cvTex
        )
        guard status == kCVReturnSuccess, let cvTex else {
            logTextureFailure(pixelFormat: pixelFormat, reason: "CVMetalTexture creation failed status=\(status)")
            return nil
        }
        guard let texture = CVMetalTextureGetTexture(cvTex) else {
            logTextureFailure(pixelFormat: pixelFormat, reason: "CVMetalTexture has no MTLTexture")
            return nil
        }
        return (texture, cvTex)
    }

    private func logTextureFailure(pixelFormat: OSType, reason: String) {
        let key = "\(pixelFormat):\(reason)"
        guard lastLoggedTextureFailure != key else { return }
        lastLoggedTextureFailure = key
        NSLog("[TetherXDR] Metal video texture rejected format=0x%08X: %@", pixelFormat, reason)
    }
}

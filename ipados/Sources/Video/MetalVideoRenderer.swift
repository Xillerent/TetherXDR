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
    private var latestBaseBuffer: CVPixelBuffer?
    private var latestChromaBuffer: CVPixelBuffer?
    private var latestColorSpace: TxdrColorSpace = .displayP3Sdr
    private var latestChromaMode: TxdrChromaMode = .yuv420
    private var latestFullRange: Bool = false
    private var hasNewFrame: Bool = false
    private var oledBlackMode: Bool = false
    private var oledPixelShiftEnabled: Bool = false
    private var shiftCounter: UInt64 = 0

    // Telemetry callback (render duration us)
    var onFramePresented: ((UInt32) -> Void)?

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
        layer.maximumDrawableCount = 2 // Minimum presentation queue latency at 120Hz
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
        oledBlackMode = enabled
        hasNewFrame = true
        frameLock.unlock()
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
        latestBaseBuffer = baseBuffer
        latestChromaBuffer = chromaBuffer
        latestColorSpace = colorSpace
        latestChromaMode = chromaMode
        latestFullRange = fullRange
        hasNewFrame = true
        frameLock.unlock()
    }

    func renderOnVSync(screen: UIScreen?) {
        guard let layer = metalLayer, let cache = textureCache else { return }

        frameLock.lock()
        let shouldRender = hasNewFrame || oledBlackMode
        let baseBuf = latestBaseBuffer
        let chromaBuf = latestChromaBuffer
        let cs = latestColorSpace
        let cm = latestChromaMode
        let fr = latestFullRange
        let isBlack = oledBlackMode
        let shiftOn = oledPixelShiftEnabled
        hasNewFrame = false
        frameLock.unlock()

        guard shouldRender else { return }
        if !isBlack && baseBuf == nil { return }

        let startUs = MonotonicClock.nowMicros()

        autoreleasepool {
            guard let drawable = layer.nextDrawable(),
                  let cmdBuf = commandQueue.makeCommandBuffer() else { return }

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
                guard let texY = makeTexture(from: base, planeIndex: 0, cache: cache),
                      let texUV = makeTexture(from: base, planeIndex: 1, cache: cache) else {
                    enc.endEncoding()
                    return
                }
                enc.setFragmentTexture(texY, index: 0)
                enc.setFragmentTexture(texUV, index: 1)
                if uniforms.chromaMode == 1, let cBuf = chromaBuf,
                   let texC = makeTexture(from: cBuf, planeIndex: 0, cache: cache) {
                    enc.setFragmentTexture(texC, index: 2)
                } else {
                    enc.setFragmentTexture(texY, index: 2)
                }
            }

            enc.setFragmentBytes(&uniforms, length: MemoryLayout<RenderUniforms>.stride, index: 0)
            enc.drawPrimitives(type: .triangle, vertexStart: 0, vertexCount: 3)
            enc.endEncoding()

            cmdBuf.present(drawable)
            cmdBuf.addCompletedHandler { [weak self] _ in
                let elapsed = UInt32(min(UInt64(UInt32.max), MonotonicClock.nowMicros() &- startUs))
                self?.onFramePresented?(elapsed)
            }
            cmdBuf.commit()
        }
    }

    private func makeTexture(from pixelBuffer: CVPixelBuffer, planeIndex: Int, cache: CVMetalTextureCache) -> MTLTexture? {
        let pixelFormat = CVPixelBufferGetPixelFormatType(pixelBuffer)
        let width = CVPixelBufferGetWidthOfPlane(pixelBuffer, planeIndex)
        let height = CVPixelBufferGetHeightOfPlane(pixelBuffer, planeIndex)

        let mtlFormat: MTLPixelFormat
        let is10Bit = (pixelFormat == kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange ||
                       pixelFormat == kCVPixelFormatType_420YpCbCr10BiPlanarFullRange)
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
        guard status == kCVReturnSuccess, let cvTex else { return nil }
        return CVMetalTextureGetTexture(cvTex)
    }
}

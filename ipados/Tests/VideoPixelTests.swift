import CoreVideo
import Foundation

@main
private enum VideoPixelTests {
    static func main() throws {
        let data = try Data(contentsOf: URL(fileURLWithPath: CommandLine.arguments[1]))
        let decoder = HevcStreamDecoder()
        guard let image = decoder.decodeAnnexB(data, width: 2420, height: 1668) else {
            fatalError("VideoToolbox failed to decode the captured Windows IDR")
        }
        let format = CVPixelBufferGetPixelFormatType(image)
        precondition(format == kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange, "Unexpected output FourCC \(format)")
        precondition(CVPixelBufferGetPlaneCount(image) == 2)
        precondition(CVPixelBufferGetWidthOfPlane(image, 0) == 2420 && CVPixelBufferGetHeightOfPlane(image, 0) == 1668)
        precondition(CVPixelBufferGetWidthOfPlane(image, 1) == 1210 && CVPixelBufferGetHeightOfPlane(image, 1) == 834)
        precondition(CVPixelBufferLockBaseAddress(image, .readOnly) == kCVReturnSuccess)
        defer { CVPixelBufferUnlockBaseAddress(image, .readOnly) }

        // Reference samples from FFmpeg's independent 10-bit decode of this NVENC IDR.
        let expected = [[64, 514, 514], [127, 963, 472], [693, 167, 105], [756, 617, 64],
                        [251, 410, 963], [314, 860, 922], [880, 64, 555], [943, 514, 514]]
        for (bar, reference) in expected.enumerated() {
            let x = (2 * bar + 1) * 2420 / 16
            let y = 1668 / 2
            let c = (x / 2) * 2
            let actual = [sample(image, plane: 0, x: x, y: y),
                          sample(image, plane: 1, x: c, y: y / 2),
                          sample(image, plane: 1, x: c + 1, y: y / 2)]
            for (a, e) in zip(actual, reference) {
                precondition(abs(a - e) <= 8, "Color bar \(bar) decoded as \(actual), expected \(reference)")
            }
        }
        print("VideoToolbox decoded all eight Windows color bars into x420 with matching Y, Cb and Cr")
    }

    private static func sample(_ image: CVPixelBuffer, plane: Int, x: Int, y: Int) -> Int {
        let base = CVPixelBufferGetBaseAddressOfPlane(image, plane)!
        let offset = CVPixelBufferGetBytesPerRowOfPlane(image, plane) * y + x * 2
        let word = base.load(fromByteOffset: offset, as: UInt16.self)
        return Int(UInt16(littleEndian: word) >> 6)
    }
}

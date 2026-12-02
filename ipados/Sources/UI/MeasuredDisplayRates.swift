import Foundation

struct MeasuredDisplayRates {
    let vsyncHz: Double
    let decodedFps: Double
    let submittedFps: Double
    let contentFps: Double

    init(vsyncCallbacks: Int, decodedFrames: Int, submittedFrames: Int,
         presentedFrames: Int, elapsed: TimeInterval) {
        guard elapsed > 0 else {
            vsyncHz = 0
            decodedFps = 0
            submittedFps = 0
            contentFps = 0
            return
        }
        vsyncHz = Double(vsyncCallbacks) / elapsed
        decodedFps = Double(decodedFrames) / elapsed
        submittedFps = Double(submittedFrames) / elapsed
        contentFps = Double(presentedFrames) / elapsed
    }
}

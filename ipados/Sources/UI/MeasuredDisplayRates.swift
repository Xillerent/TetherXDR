import Foundation

struct MeasuredDisplayRates {
    let vsyncHz: Double
    let contentFps: Double

    init(vsyncCallbacks: Int, presentedFrames: Int, elapsed: TimeInterval) {
        guard elapsed > 0 else {
            vsyncHz = 0
            contentFps = 0
            return
        }
        vsyncHz = Double(vsyncCallbacks) / elapsed
        contentFps = Double(presentedFrames) / elapsed
    }
}

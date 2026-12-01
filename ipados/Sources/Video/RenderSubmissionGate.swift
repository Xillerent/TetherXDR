import Foundation

/// Tracks the newest frame until its Metal command buffer completes successfully.
struct RenderSubmissionGate {
    private(set) var pendingGeneration: UInt64?
    private var nextGeneration: UInt64 = 0

    mutating func markPending() -> UInt64 {
        nextGeneration &+= 1
        pendingGeneration = nextGeneration
        return nextGeneration
    }

    mutating func didCompleteSuccessfully(generation: UInt64) {
        guard pendingGeneration == generation else { return }
        pendingGeneration = nil
    }
}

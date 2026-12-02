import Foundation

/// Tracks the newest frame until its Metal command buffer completes successfully.
struct RenderSubmissionGate {
    private(set) var pendingGeneration: UInt64?
    private(set) var presentationRevision: UInt64 = 0
    private var nextGeneration: UInt64 = 0

    mutating func markPending(invalidatesInFlight: Bool = false) -> UInt64 {
        nextGeneration &+= 1
        pendingGeneration = nextGeneration
        if invalidatesInFlight {
            presentationRevision &+= 1
        }
        return nextGeneration
    }

    func canCommit(snapshotRevision: UInt64) -> Bool {
        presentationRevision == snapshotRevision
    }

    mutating func reset() {
        presentationRevision &+= 1
        pendingGeneration = nil
    }

    mutating func didCompleteSuccessfully(generation: UInt64) {
        guard pendingGeneration == generation else { return }
        pendingGeneration = nil
    }
}

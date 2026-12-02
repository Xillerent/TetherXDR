import Foundation

/// Bounded FIFO for decoded frames awaiting one-vsync-at-a-time submission.
/// In-flight frames are tracked separately by the renderer.
struct RenderSubmissionGate {
    static let maxPendingFrames = 2

    private(set) var pendingGeneration: UInt64?
    private(set) var presentationRevision: UInt64 = 0
    private var pending: [UInt64] = []
    private var nextGeneration: UInt64 = 0
    private var highestCompletedGeneration: UInt64 = 0
    private var highestSubmittedGeneration: UInt64 = 0

    struct RetryResult {
        let accepted: Bool
        let droppedGeneration: UInt64?
    }

    /// Adds one immutable decoded-frame snapshot to the FIFO and returns any
    /// generation evicted to keep the queue bounded.
    mutating func markPending(invalidatesInFlight: Bool = false) -> (generation: UInt64, dropped: UInt64?) {
        if invalidatesInFlight {
            presentationRevision &+= 1
            pending.removeAll()
        }
        nextGeneration &+= 1
        let generation = nextGeneration
        pending.append(generation)
        let dropped = pending.count > Self.maxPendingFrames ? pending.removeFirst() : nil
        pendingGeneration = pending.first
        return (generation, dropped)
    }

    func canCommit(snapshotRevision: UInt64) -> Bool {
        presentationRevision == snapshotRevision
    }

    func canSubmit(generation: UInt64, snapshotRevision: UInt64) -> Bool {
        presentationRevision == snapshotRevision && generation >= highestSubmittedGeneration
    }

    /// Called only once a command buffer is committed for this snapshot.
    mutating func didSubmit(generation: UInt64) {
        if let index = pending.firstIndex(of: generation) {
            pending.remove(at: index)
        }
        highestSubmittedGeneration = max(highestSubmittedGeneration, generation)
        pendingGeneration = pending.first
    }

    mutating func discard(generation: UInt64) {
        pending.removeAll { $0 == generation }
        pendingGeneration = pending.first
    }

    mutating func reset() {
        presentationRevision &+= 1
        pending.removeAll()
        pendingGeneration = nil
    }

    /// Successful completions make retries of this or any older generation stale.
    mutating func didCompleteSuccessfully(generation: UInt64) {
        highestCompletedGeneration = max(highestCompletedGeneration, generation)
    }

    /// A transient GPU failure returns the snapshot to the FIFO unless a newer
    /// generation has already completed. Queue order is preserved and bounded.
    mutating func retry(generation: UInt64) -> RetryResult {
        guard generation > highestCompletedGeneration,
              generation >= highestSubmittedGeneration,
              !pending.contains(generation) else {
            return RetryResult(accepted: false, droppedGeneration: nil)
        }
        let insertion = pending.firstIndex(where: { $0 > generation }) ?? pending.endIndex
        pending.insert(generation, at: insertion)
        let dropped = pending.count > Self.maxPendingFrames ? pending.removeFirst() : nil
        pendingGeneration = pending.first
        return RetryResult(accepted: dropped.map { $0 != generation } ?? true,
                           droppedGeneration: dropped)
    }

    var pendingGenerations: [UInt64] { pending }
}

import Foundation

/// Holds Pencil events briefly when UIKit says their force estimate will be updated.
///
/// Events remain in arrival order. Unmatched or late estimate updates are ignored,
/// so this buffer never replays an event after newer stroke data has been emitted.
struct PencilPressureBuffer {
    private struct Entry {
        var event: TxdrPenEvent
        var estimationID: Int?
        var deadline: TimeInterval?
    }

    private static let pendingLifetime: TimeInterval = 0.008
    private static let maximumPendingCount = 24

    private var entries: [Entry] = []

    private(set) var queuedCount = 0
    private(set) var correctedCount = 0
    private(set) var expiredCount = 0

    var isEmpty: Bool { entries.isEmpty }

    var nextDeadline: TimeInterval? {
        entries.compactMap { $0.deadline }.min()
    }

    mutating func append(_ event: TxdrPenEvent, estimationID: Int?, now: TimeInterval) {
        let pendingID = estimationID
        entries.append(Entry(
            event: event,
            estimationID: pendingID,
            deadline: pendingID == nil ? nil : now + Self.pendingLifetime
        ))
        queuedCount += 1
    }

    mutating func correctPressure(estimationID: Int, pressure: Float) {
        guard let index = entries.firstIndex(where: { $0.estimationID == estimationID }) else {
            return
        }
        entries[index].event.pressure = pressure
        entries[index].estimationID = nil
        entries[index].deadline = nil
        correctedCount += 1
    }

    mutating func drain(now: TimeInterval, flush: Bool = false) -> [TxdrPenEvent] {
        let overflow = max(0, entries.count - Self.maximumPendingCount)
        for index in entries.indices {
            guard entries[index].estimationID != nil else { continue }
            if flush || index < overflow || (entries[index].deadline.map { $0 <= now } ?? false) {
                entries[index].estimationID = nil
                entries[index].deadline = nil
                expiredCount += 1
            }
        }

        let readyCount = entries.firstIndex { $0.estimationID != nil } ?? entries.count
        guard readyCount > 0 else { return [] }
        let ready = entries.prefix(readyCount).map { $0.event }
        entries.removeFirst(readyCount)
        return ready
    }

    mutating func reset() {
        entries.removeAll(keepingCapacity: true)
        queuedCount = 0
        correctedCount = 0
        expiredCount = 0
    }
}

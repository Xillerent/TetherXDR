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

    private static let downPendingLifetime: TimeInterval = 0.008
    private static let movePendingLifetime: TimeInterval = 0.004
    private static let maximumPendingCount = 24

    private var entries: [Entry] = []

    private(set) var queuedCount = 0
    private(set) var correctedCount = 0
    private(set) var expiredCount = 0

    var isEmpty: Bool { entries.isEmpty }

    var nextDeadline: TimeInterval? {
        var earliest: TimeInterval?
        for entry in entries {
            guard let deadline = entry.deadline else { continue }
            if let current = earliest, deadline >= current { continue }
            else {
                earliest = deadline
            }
        }
        return earliest
    }

    mutating func append(_ event: TxdrPenEvent, estimationID: Int?, now: TimeInterval) {
        let pendingID = estimationID
        let pendingLifetime = event.state == 1 ? Self.downPendingLifetime : Self.movePendingLifetime
        entries.append(Entry(
            event: event,
            estimationID: pendingID,
            deadline: pendingID == nil ? nil : now + pendingLifetime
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

        var readyCount = 0
        while readyCount < entries.count, entries[readyCount].estimationID == nil {
            readyCount += 1
        }
        guard readyCount > 0 else { return [] }
        var ready: [TxdrPenEvent] = []
        ready.reserveCapacity(readyCount)
        for entry in entries.prefix(readyCount) {
            ready.append(entry.event)
        }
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

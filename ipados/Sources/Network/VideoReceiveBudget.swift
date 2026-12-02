import Foundation

/// Bounds packets accepted for serial decode. A ticket is tied to one connection
/// generation and can be released at most once.
final class VideoReceiveBudget {
    struct Ticket: Hashable {
        fileprivate let generation: UInt64
        fileprivate let id: UInt64
    }

    let capacity: Int
    private let lock = NSLock()
    private var generation: UInt64 = 0
    private var nextID: UInt64 = 0
    private var outstanding: Set<Ticket> = []

    init(capacity: Int = 4) {
        precondition(capacity > 0)
        self.capacity = capacity
    }

    func beginConnection() -> UInt64 {
        lock.lock()
        defer { lock.unlock() }
        generation &+= 1
        outstanding.removeAll(keepingCapacity: true)
        return generation
    }

    func endConnection(_ token: UInt64) {
        lock.lock()
        defer { lock.unlock() }
        guard generation == token else { return }
        generation &+= 1
        outstanding.removeAll(keepingCapacity: true)
    }

    func reserve(_ token: UInt64) -> Ticket? {
        lock.lock()
        defer { lock.unlock() }
        guard generation == token, outstanding.count < capacity else { return nil }
        nextID &+= 1
        let ticket = Ticket(generation: token, id: nextID)
        outstanding.insert(ticket)
        return ticket
    }

    /// Returns true only when this exact ticket was outstanding and capacity
    /// has become available. Stale and duplicate callbacks are harmless.
    func release(_ ticket: Ticket) -> Bool {
        lock.lock()
        defer { lock.unlock() }
        guard generation == ticket.generation,
              outstanding.remove(ticket) != nil else { return false }
        return outstanding.count < capacity
    }

    func canReceive(_ token: UInt64) -> Bool {
        lock.lock()
        defer { lock.unlock() }
        return generation == token && outstanding.count < capacity
    }
}

import Foundation

/// TXDR bytes consumed or sent by the stream socket during this app session.
final class StreamTrafficCounter {
    private let lock = NSLock()
    private var bytes: UInt64 = 0

    var total: UInt64 { lock.withLock { bytes } }

    func record(_ count: Int) {
        lock.withLock { bytes += UInt64(count) }
    }

    func reset() {
        lock.withLock { bytes = 0 }
    }
}

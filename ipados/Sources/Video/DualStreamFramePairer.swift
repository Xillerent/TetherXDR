struct DualStreamFramePairer<BaseFrame, Metadata> {
    private struct Pending {
        let frameId: UInt32
        let base: BaseFrame
        let metadata: Metadata
    }

    private var pending: Pending?

    mutating func storeBase(frameId: UInt32, frame: BaseFrame, metadata: Metadata) {
        pending = Pending(frameId: frameId, base: frame, metadata: metadata)
    }

    mutating func takePair<ChromaFrame>(frameId: UInt32, chroma: ChromaFrame)
        -> (base: BaseFrame, chroma: ChromaFrame, metadata: Metadata)? {
        guard let pending, pending.frameId == frameId else { return nil }
        self.pending = nil
        return (pending.base, chroma, pending.metadata)
    }

    mutating func reset() {
        pending = nil
    }
}

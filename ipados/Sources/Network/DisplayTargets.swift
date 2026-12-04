import Foundation

private extension Data {
    func displayString(at offset: Int, length: Int) -> String? {
        let field = dropFirst(offset).prefix(length)
        guard let terminator = field.firstIndex(of: 0) else { return nil }
        return String(bytes: field.prefix(upTo: terminator), encoding: .utf8)
    }
}

struct TxdrDisplayTarget: Identifiable, Equatable {
    let id: String
    let name: String
    let width: UInt16
    let height: UInt16
    let scale: UInt16
    let refreshRate: UInt16
    let isPrimary: Bool
    let isHDR: Bool

    static func decodeList(_ data: Data) -> [Self]? {
        guard data.count >= 2 else { return nil }
        let count = Int(data.readLE(UInt16.self, at: 0))
        guard count <= 32, data.count == 2 + count * 137 else { return nil }
        var targets: [Self] = []
        var seen = Set<String>()
        for index in 0..<count {
            let offset = 2 + index * 137
            guard let id = data.displayString(at: offset, length: 32), !id.isEmpty,
                  seen.insert(id).inserted,
                  let name = data.displayString(at: offset + 32, length: 96) else { return nil }
            let width = data.readLE(UInt16.self, at: offset + 128)
            let height = data.readLE(UInt16.self, at: offset + 130)
            let scale = data.readLE(UInt16.self, at: offset + 132)
            let refreshRate = data.readLE(UInt16.self, at: offset + 134)
            let flags = data[data.startIndex + offset + 136]
            guard width > 0, height > 0, scale > 0 else { return nil }
            targets.append(Self(id: id, name: name.isEmpty ? id : name, width: width, height: height,
                                scale: scale, refreshRate: refreshRate,
                                isPrimary: flags & 1 != 0, isHDR: flags & 2 != 0))
        }
        return targets
    }
}

struct TxdrDisplaySelection: Equatable {
    static let recoveryRequestID = UInt32.max

    var id = ""
    var width: UInt16 = 0
    var height: UInt16 = 0
    var scale: UInt16 = 0

    func encode(requestID: UInt32) -> Data {
        let idBytes = Array(id.utf8.prefix(31))
        var data = Data(capacity: 42)
        data.appendLE(requestID)
        data.append(contentsOf: idBytes)
        data.append(contentsOf: repeatElement(UInt8(0), count: 32 - idBytes.count))
        data.appendLE(width)
        data.appendLE(height)
        data.appendLE(scale)
        return data
    }
}

struct TxdrDisplayTargetStatus: Equatable {
    enum Result: UInt8 {
        case active, invalid, reverted, busy
    }

    let requestID: UInt32
    let id: String
    let sourceWidth: UInt16
    let sourceHeight: UInt16
    let outputWidth: UInt16
    let outputHeight: UInt16
    let scale: UInt16
    let result: Result

    var selection: TxdrDisplaySelection {
        TxdrDisplaySelection(id: id, width: outputWidth, height: outputHeight, scale: scale)
    }

    init?(data: Data) {
        guard data.count == 47, let id = data.displayString(at: 4, length: 32),
              let result = Result(rawValue: data[data.startIndex + 46]) else { return nil }
        requestID = data.readLE(UInt32.self, at: 0)
        self.id = id
        sourceWidth = data.readLE(UInt16.self, at: 36)
        sourceHeight = data.readLE(UInt16.self, at: 38)
        outputWidth = data.readLE(UInt16.self, at: 40)
        outputHeight = data.readLE(UInt16.self, at: 42)
        scale = data.readLE(UInt16.self, at: 44)
        self.result = result
        guard id.isEmpty || (sourceWidth > 0 && sourceHeight > 0 && outputWidth > 0 &&
                            outputHeight > 0 && scale > 0) else { return nil }
    }

    func presentationSize(in bounds: CGSize, nativeScale: CGFloat) -> CGSize? {
        guard !id.isEmpty, nativeScale > 0, bounds.width > 0, bounds.height > 0 else { return nil }
        let aspect = CGFloat(sourceWidth) / CGFloat(sourceHeight)
        let fitWidth = min(bounds.width, bounds.height * aspect)
        // The DPI setting gives the output a logical size, capped to the iPad viewport.
        let logicalWidth = CGFloat(outputWidth) * 100 / CGFloat(scale) / nativeScale
        let width = min(fitWidth, logicalWidth)
        return CGSize(width: width, height: width / aspect)
    }
}

import Foundation

enum HEVCAnnexBParser {
    /// Splits an Annex-B byte stream into bare NAL units, omitting start codes
    /// and the trailing_zero_8bits padding allowed by the byte-stream format.
    static func split(_ data: Data) -> [Data] {
        var units: [Data] = []
        let count = data.count
        guard count >= 4 else { return units }

        data.withUnsafeBytes { raw in
            guard let ptr = raw.bindMemory(to: UInt8.self).baseAddress else { return }
            var i = 0
            var currentStart = -1

            while i < count {
                var startCodeLen = 0
                if i + 3 < count && ptr[i] == 0 && ptr[i + 1] == 0 && ptr[i + 2] == 0 && ptr[i + 3] == 1 {
                    startCodeLen = 4
                } else if i + 2 < count && ptr[i] == 0 && ptr[i + 1] == 0 && ptr[i + 2] == 1 {
                    startCodeLen = 3
                }

                if startCodeLen > 0 {
                    if currentStart >= 0 && i > currentStart {
                        var nalEnd = i
                        while nalEnd > currentStart && ptr[nalEnd - 1] == 0 {
                            nalEnd -= 1
                        }
                        if nalEnd > currentStart {
                            units.append(Data(bytes: ptr.advanced(by: currentStart), count: nalEnd - currentStart))
                        }
                    }
                    i += startCodeLen
                    currentStart = i
                } else {
                    i += 1
                }
            }

            if currentStart >= 0 && currentStart < count {
                var nalEnd = count
                while nalEnd > currentStart && ptr[nalEnd - 1] == 0 {
                    nalEnd -= 1
                }
                if nalEnd > currentStart {
                    units.append(Data(bytes: ptr.advanced(by: currentStart), count: nalEnd - currentStart))
                }
            }
        }
        return units
    }
}

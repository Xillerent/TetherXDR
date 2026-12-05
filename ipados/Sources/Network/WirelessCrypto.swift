import CryptoKit
import Foundation
import Network
import Security

/// Pairing authentication and authenticated record protection for wireless sessions.
final class WirelessCrypto {
    private static let maximumPlaintext = 32 * 1024 * 1024 + 32
    private let rawKey: Data
    private var hostToIPadKey: SymmetricKey?
    private var iPadToHostKey: SymmetricKey?
    private var sendSequence: UInt64 = 0
    private var receiveSequence: UInt64 = 0

    var relayRoom: String {
        let digest = Self.hmac(key: rawKey, message: Data("TetherXDR W1 relay room".utf8))
        return digest.prefix(16).map { String(format: "%02x", $0) }.joined()
    }

    static func isPairingKey(_ value: String) -> Bool {
        let bytes = Array(value.utf8)
        return bytes.count == 64 && bytes.allSatisfy {
            (48...57).contains($0) || (65...70).contains($0) || (97...102).contains($0)
        }
    }

    init?(pairingKey: String) {
        guard Self.isPairingKey(pairingKey) else { return nil }
        var keyBytes = [UInt8]()
        keyBytes.reserveCapacity(32)
        let chars = Array(pairingKey.utf8)
        for i in stride(from: 0, to: chars.count, by: 2) {
            guard let hi = Self.hex(chars[i]), let lo = Self.hex(chars[i + 1]) else { return nil }
            keyBytes.append((hi << 4) | lo)
        }
        let key = Data(keyBytes)
        rawKey = key
    }

    func authenticate(on connection: NWConnection, viaRelay: Bool, completion: @escaping (Bool) -> Void) {
        let once = CompletionOnce(completion)
        let beginHandshake = { [self] in self.performHandshake(on: connection, completion: { once.call($0) }) }
        guard viaRelay else { beginHandshake(); return }
        let registration = Data("TXR1 IPAD \(relayRoom)\n".utf8)
        connection.send(content: registration, completion: .contentProcessed { error in
            guard error == nil else { once.call(false); return }
            Self.receiveExactly(3, on: connection) { response in
                guard response == Data("OK\n".utf8) else { once.call(false); return }
                beginHandshake()
            }
        })
    }

    func seal(_ plaintext: Data) -> Data? {
        guard let iPadToHostKey, plaintext.count >= 32, plaintext.count <= Self.maximumPlaintext,
              sendSequence < UInt64.max else { return nil }
        let recordLength = plaintext.count + 16
        guard recordLength <= Int(UInt32.max) else { return nil }
        let lengthBytes = Self.le32(UInt32(recordLength))
        let nonce = Self.nonce(sequence: sendSequence)
        guard let sealed = try? AES.GCM.seal(plaintext, using: iPadToHostKey, nonce: nonce, authenticating: lengthBytes) else { return nil }
        var result = lengthBytes
        result.append(sealed.ciphertext)
        result.append(sealed.tag)
        sendSequence += 1
        return result
    }

    func receive(on connection: NWConnection, completion: @escaping (Data?, Int) -> Void) {
        guard let hostToIPadKey, receiveSequence < UInt64.max else { completion(nil, 0); return }
        Self.receiveExactly(4, on: connection) { [self] prefix in
            guard let prefix, let rawLength = Self.readLE32(prefix),
                  rawLength >= 48, rawLength <= UInt32(Self.maximumPlaintext + 16) else {
                completion(nil, prefix?.count ?? 0); return
            }
            let length = Int(rawLength)
            Self.receiveExactly(length, on: connection) { [self] body in
                let byteCount = prefix.count + (body?.count ?? 0)
                guard let body, body.count == length else { completion(nil, byteCount); return }
                let cipherEnd = body.count - 16
                let ciphertext = Data(body.prefix(cipherEnd))
                let tag = Data(body.suffix(16))
                let box = try? AES.GCM.SealedBox(nonce: Self.nonce(sequence: receiveSequence),
                                                  ciphertext: ciphertext, tag: tag)
                guard let box,
                      let plaintext = try? AES.GCM.open(box, using: hostToIPadKey, authenticating: prefix),
                      plaintext.count >= 32, plaintext.count <= Self.maximumPlaintext else {
                    completion(nil, byteCount); return
                }
                receiveSequence += 1
                completion(plaintext, byteCount)
            }
        }
    }

    private func performHandshake(on connection: NWConnection, completion: @escaping (Bool) -> Void) {
        var clientNonce = [UInt8](repeating: 0, count: 32)
        guard SecRandomCopyBytes(kSecRandomDefault, clientNonce.count, &clientNonce) == errSecSuccess else {
            completion(false); return
        }
        let client = Data(clientNonce)
        var hello = Data("TXW1".utf8)
        hello.append(client)
        connection.send(content: hello, completion: .contentProcessed { [self] error in
            guard error == nil else { completion(false); return }
            Self.receiveExactly(68, on: connection) { [self] response in
                guard let response, response.prefix(4) == Data("TXW1".utf8) else { completion(false); return }
                let host = response.subdata(in: 4..<36)
                let proof = Data(response.suffix(32))
                let transcript = client + host
                let message = Data("TetherXDR W1 host proof".utf8) + transcript
                guard HMAC<SHA256>.isValidAuthenticationCode(proof, authenticating: message,
                                                              using: SymmetricKey(data: rawKey)) else {
                    completion(false); return
                }
                let ipadProofMessage = Data("TetherXDR W1 iPad proof".utf8) + transcript
                let ipadProof = Self.hmac(key: rawKey, message: ipadProofMessage)
                connection.send(content: ipadProof, completion: .contentProcessed { [self] sendError in
                    guard sendError == nil else { completion(false); return }
                    hostToIPadKey = SymmetricKey(data: Self.hmac(key: rawKey,
                        message: Data("TetherXDR W1 host to iPad".utf8) + transcript))
                    iPadToHostKey = SymmetricKey(data: Self.hmac(key: rawKey,
                        message: Data("TetherXDR W1 iPad to host".utf8) + transcript))
                    completion(true)
                })
            }
        })
    }

    private static func receiveExactly(_ count: Int, on connection: NWConnection, completion: @escaping (Data?) -> Void) {
        connection.receive(minimumIncompleteLength: count, maximumLength: count) { data, _, _, error in
            guard error == nil, let data, data.count == count else { completion(nil); return }
            completion(data)
        }
    }

    private static func hmac(key: Data, message: Data) -> Data {
        Data(HMAC<SHA256>.authenticationCode(for: message, using: SymmetricKey(data: key)))
    }

    private static func nonce(sequence: UInt64) -> AES.GCM.Nonce {
        var bytes = Data([0, 0, 0, 0])
        var value = sequence.littleEndian
        withUnsafeBytes(of: &value) { bytes.append(contentsOf: $0) }
        return try! AES.GCM.Nonce(data: bytes)
    }

    private static func le32(_ value: UInt32) -> Data {
        var v = value.littleEndian
        return withUnsafeBytes(of: &v) { Data($0) }
    }

    private static func readLE32(_ data: Data) -> UInt32? {
        guard data.count == 4 else { return nil }
        return data.withUnsafeBytes { $0.loadUnaligned(as: UInt32.self).littleEndian }
    }

    private static func hex(_ byte: UInt8) -> UInt8? {
        switch byte {
        case 48...57: return byte - 48
        case 65...70: return byte - 55
        case 97...102: return byte - 87
        default: return nil
        }
    }
}

private final class CompletionOnce {
    private let lock = NSLock()
    private var completion: ((Bool) -> Void)?
    init(_ completion: @escaping (Bool) -> Void) { self.completion = completion }
    func call(_ value: Bool) {
        lock.lock()
        let callback = completion
        completion = nil
        lock.unlock()
        callback?(value)
    }
}

#include "transport/wireless_crypto.h"
#include "core/logger.h"

#include <windows.h>
#include <bcrypt.h>
#include <algorithm>
#include <limits>
#include <array>
#include <climits>
#include <cstring>
#include <limits>

namespace tetherxdr {
namespace {
constexpr size_t kKeyBytes = 32;
constexpr size_t kNonceBytes = 12;
constexpr size_t kTagBytes = 16;
constexpr uint32_t kMinPlaintext = 32;
constexpr uint32_t kMaxPlaintext = 32u * 1024u * 1024u + 32u;
constexpr ULONG kMaxRecord = kMaxPlaintext + static_cast<uint32_t>(kTagBytes);

template <size_t N> struct WipeArray final {
    std::array<uint8_t, N>& value;
    ~WipeArray() { SecureZeroMemory(value.data(), value.size()); }
};

struct Alg final {
    BCRYPT_ALG_HANDLE h = nullptr;
    ~Alg() { if (h) BCryptCloseAlgorithmProvider(h, 0); }
};
struct Hash final {
    BCRYPT_HASH_HANDLE h = nullptr;
    ~Hash() { if (h) BCryptDestroyHash(h); }
};
struct Key final {
    BCRYPT_KEY_HANDLE h = nullptr;
    ~Key() { if (h) BCryptDestroyKey(h); }
};

bool Random(uint8_t* dst, ULONG size) {
    return BCryptGenRandom(nullptr, dst, size, BCRYPT_USE_SYSTEM_PREFERRED_RNG) >= 0;
}

bool Hmac(const uint8_t* key, ULONG keySize, const uint8_t* data, ULONG dataSize,
          std::array<uint8_t, 32>& out) {
    Alg alg;
    if (BCryptOpenAlgorithmProvider(&alg.h, BCRYPT_SHA256_ALGORITHM, nullptr,
                                    BCRYPT_ALG_HANDLE_HMAC_FLAG) < 0) return false;
    ULONG objSize = 0, got = 0;
    if (BCryptGetProperty(alg.h, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objSize),
                          sizeof(objSize), &got, 0) < 0) return false;
    std::vector<uint8_t> object(objSize);
    Hash hash;
    if (BCryptCreateHash(alg.h, &hash.h, object.data(), objSize,
                         const_cast<PUCHAR>(key), keySize, 0) < 0) return false;
    if (dataSize && BCryptHashData(hash.h, const_cast<PUCHAR>(data), dataSize, 0) < 0) return false;
    return BCryptFinishHash(hash.h, out.data(), static_cast<ULONG>(out.size()), 0) >= 0;
}

bool DecodeKey(const std::string& text, std::array<uint8_t, 32>& out) {
    if (text.size() != 64) return false;
    auto nibble = [](unsigned char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < out.size(); ++i) {
        const int hi = nibble(static_cast<unsigned char>(text[i * 2]));
        const int lo = nibble(static_cast<unsigned char>(text[i * 2 + 1]));
        if (hi < 0 || lo < 0) return false;
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

bool ConstantTimeEqual(const uint8_t* a, const uint8_t* b, size_t n) {
    uint8_t diff = 0;
    for (size_t i = 0; i < n; ++i) diff |= static_cast<uint8_t>(a[i] ^ b[i]);
    return diff == 0;
}

bool ReadExact(SOCKET s, void* dst, size_t size) {
    auto* p = static_cast<char*>(dst);
    size_t offset = 0;
    while (offset < size) {
        const int chunk = static_cast<int>(std::min<size_t>(size - offset, INT_MAX));
        const int n = recv(s, p + offset, chunk, 0);
        if (n <= 0) return false;
        offset += static_cast<size_t>(n);
    }
    return true;
}

bool WriteExact(SOCKET s, const void* src, size_t size) {
    const auto* p = static_cast<const char*>(src);
    size_t offset = 0;
    while (offset < size) {
        const int chunk = static_cast<int>(std::min<size_t>(size - offset, INT_MAX));
        const int n = send(s, p + offset, chunk, 0);
        if (n <= 0) return false;
        offset += static_cast<size_t>(n);
    }
    return true;
}

bool ReadExactDeadline(SOCKET s, void* dst, size_t size, DWORD durationMs, std::stop_token stop = {}) {
    const ULONGLONG deadline = GetTickCount64() + durationMs;
    auto* p = static_cast<char*>(dst);
    size_t offset = 0;
    while (offset < size) {
        const ULONGLONG now = GetTickCount64();
        if (stop.stop_requested() || now >= deadline) return false;
        const DWORD remain = std::min<DWORD>(static_cast<DWORD>(deadline - now), 100);
        fd_set readSet; FD_ZERO(&readSet); FD_SET(s, &readSet);
        timeval tv{static_cast<long>(remain / 1000), static_cast<long>((remain % 1000) * 1000)};
        const int ready = select(0, &readSet, nullptr, nullptr, &tv);
        if (ready < 0) return false;
        if (!ready) continue;
        const int n = recv(s, p + offset, static_cast<int>(std::min<size_t>(size - offset, INT_MAX)), 0);
        if (n <= 0) return false;
        offset += static_cast<size_t>(n);
    }
    return true;
}

bool WriteExactDeadline(SOCKET s, const void* src, size_t size, DWORD durationMs, std::stop_token stop = {}) {
    const ULONGLONG deadline = GetTickCount64() + durationMs;
    const auto* p = static_cast<const char*>(src);
    size_t offset = 0;
    while (offset < size) {
        const ULONGLONG now = GetTickCount64();
        if (stop.stop_requested() || now >= deadline) return false;
        const DWORD remain = std::min<DWORD>(static_cast<DWORD>(deadline - now), 100);
        fd_set writeSet; FD_ZERO(&writeSet); FD_SET(s, &writeSet);
        timeval tv{static_cast<long>(remain / 1000), static_cast<long>((remain % 1000) * 1000)};
        const int ready = select(0, nullptr, &writeSet, nullptr, &tv);
        if (ready < 0) return false;
        if (!ready) continue;
        const int n = send(s, p + offset, static_cast<int>(std::min<size_t>(size - offset, INT_MAX)), 0);
        if (n <= 0) return false;
        offset += static_cast<size_t>(n);
    }
    return true;
}

void StoreLe32(uint8_t* p, uint32_t v) {
    for (unsigned i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}
uint32_t LoadLe32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
void StoreLe64(uint8_t* p, uint64_t v) {
    for (unsigned i = 0; i < 8; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}

bool Derive(const std::array<uint8_t, 32>& raw, const char* label,
            const std::array<uint8_t, 32>& c, const std::array<uint8_t, 32>& h,
            std::array<uint8_t, 32>& out) {
    const size_t labelSize = std::strlen(label);
    std::vector<uint8_t> input(labelSize + c.size() + h.size());
    std::memcpy(input.data(), label, labelSize);
    std::memcpy(input.data() + labelSize, c.data(), c.size());
    std::memcpy(input.data() + labelSize + c.size(), h.data(), h.size());
    return Hmac(raw.data(), static_cast<ULONG>(raw.size()), input.data(), static_cast<ULONG>(input.size()), out);
}

bool Encrypt(const std::vector<uint8_t>& keyBytes, uint64_t seq, const uint8_t* aad,
             ULONG aadSize, const uint8_t* in, ULONG inSize, std::vector<uint8_t>& out) {
    Alg alg;
    if (BCryptOpenAlgorithmProvider(&alg.h, BCRYPT_AES_ALGORITHM, nullptr, 0) < 0 ||
        BCryptSetProperty(alg.h, BCRYPT_CHAINING_MODE,
                         reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)),
                         sizeof(BCRYPT_CHAIN_MODE_GCM), 0) < 0) return false;
    ULONG objSize = 0, got = 0;
    if (BCryptGetProperty(alg.h, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objSize), sizeof(objSize), &got, 0) < 0) return false;
    std::vector<uint8_t> object(objSize);
    Key key;
    if (BCryptGenerateSymmetricKey(alg.h, &key.h, object.data(), objSize,
                                   const_cast<PUCHAR>(keyBytes.data()), static_cast<ULONG>(keyBytes.size()), 0) < 0) return false;
    std::array<uint8_t, kNonceBytes> nonce{};
    StoreLe64(nonce.data() + 4, seq);
    std::array<uint8_t, kTagBytes> tag{};
    out.resize(static_cast<size_t>(inSize) + tag.size());
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce = nonce.data(); info.cbNonce = static_cast<ULONG>(nonce.size());
    info.pbAuthData = const_cast<PUCHAR>(aad); info.cbAuthData = aadSize;
    info.pbTag = tag.data(); info.cbTag = static_cast<ULONG>(tag.size());
    ULONG written = 0;
    if (BCryptEncrypt(key.h, const_cast<PUCHAR>(in), inSize, &info, nullptr, 0,
                      out.data(), inSize, &written, 0) < 0 || written != inSize) return false;
    std::memcpy(out.data() + written, tag.data(), tag.size());
    return true;
}

bool Decrypt(const std::vector<uint8_t>& keyBytes, uint64_t seq, const uint8_t* aad,
             ULONG aadSize, const uint8_t* in, ULONG inSize, std::vector<uint8_t>& out) {
    if (inSize < kTagBytes) return false;
    Alg alg;
    if (BCryptOpenAlgorithmProvider(&alg.h, BCRYPT_AES_ALGORITHM, nullptr, 0) < 0 ||
        BCryptSetProperty(alg.h, BCRYPT_CHAINING_MODE,
                         reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)),
                         sizeof(BCRYPT_CHAIN_MODE_GCM), 0) < 0) return false;
    ULONG objSize = 0, got = 0;
    if (BCryptGetProperty(alg.h, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objSize), sizeof(objSize), &got, 0) < 0) return false;
    std::vector<uint8_t> object(objSize);
    Key key;
    if (BCryptGenerateSymmetricKey(alg.h, &key.h, object.data(), objSize,
                                   const_cast<PUCHAR>(keyBytes.data()), static_cast<ULONG>(keyBytes.size()), 0) < 0) return false;
    std::array<uint8_t, kNonceBytes> nonce{};
    StoreLe64(nonce.data() + 4, seq);
    std::array<uint8_t, kTagBytes> tag{};
    const ULONG cipherSize = inSize - static_cast<ULONG>(tag.size());
    std::memcpy(tag.data(), in + cipherSize, tag.size());
    out.resize(cipherSize);
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce = nonce.data(); info.cbNonce = static_cast<ULONG>(nonce.size());
    info.pbAuthData = const_cast<PUCHAR>(aad); info.cbAuthData = aadSize;
    info.pbTag = tag.data(); info.cbTag = static_cast<ULONG>(tag.size());
    ULONG written = 0;
    if (BCryptDecrypt(key.h, const_cast<PUCHAR>(in), cipherSize, &info, nullptr, 0,
                      out.data(), cipherSize, &written, 0) < 0 || written != cipherSize) {
        SecureZeroMemory(out.data(), out.size()); out.clear(); return false;
    }
    return true;
}

std::string Hex(const uint8_t* data, size_t size) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string result(size * 2, '0');
    for (size_t i = 0; i < size; ++i) {
        result[i * 2] = digits[data[i] >> 4];
        result[i * 2 + 1] = digits[data[i] & 15];
    }
    return result;
}
} // namespace

WirelessCrypto::~WirelessCrypto() {
    if (!key_host_to_ipad_.empty()) SecureZeroMemory(key_host_to_ipad_.data(), key_host_to_ipad_.size());
    if (!key_ipad_to_host_.empty()) SecureZeroMemory(key_ipad_to_host_.data(), key_ipad_to_host_.size());
}

std::string WirelessCrypto::GeneratePairingKey() {
    std::array<uint8_t, kKeyBytes> bytes{};
    WipeArray<kKeyBytes> wipe{bytes};
    if (!Random(bytes.data(), static_cast<ULONG>(bytes.size()))) return {};
    return Hex(bytes.data(), bytes.size());
}

bool WirelessCrypto::IsPairingKey(const std::string& key) {
    std::array<uint8_t, kKeyBytes> decoded{};
    WipeArray<kKeyBytes> wipe{decoded};
    return DecodeKey(key, decoded);
}

std::string WirelessCrypto::PairingHmac(const std::string& hexKey, std::string_view input) {
    std::array<uint8_t, kKeyBytes> raw{};
    WipeArray<kKeyBytes> wipeRaw{raw};
    std::array<uint8_t, 32> digest{};
    if (input.size() > std::numeric_limits<ULONG>::max() || !DecodeKey(hexKey, raw)) return {};
    const bool ok = Hmac(raw.data(), static_cast<ULONG>(raw.size()),
                         reinterpret_cast<const uint8_t*>(input.data()), static_cast<ULONG>(input.size()), digest);
    SecureZeroMemory(raw.data(), raw.size());
    return ok ? Hex(digest.data(), digest.size()) : std::string{};
}

bool WirelessCrypto::VerifyPairingHmac(const std::string& hexKey, std::string_view input, std::string_view tag) {
    const std::string expected = PairingHmac(hexKey, input);
    return tag.size() == 64 && expected.size() == tag.size() &&
           ConstantTimeEqual(reinterpret_cast<const uint8_t*>(tag.data()),
                             reinterpret_cast<const uint8_t*>(expected.data()), tag.size());
}

std::string WirelessCrypto::RelayRoom(const std::string& hexKey) {
    std::array<uint8_t, kKeyBytes> raw{};
    WipeArray<kKeyBytes> wipeRaw{raw};
    if (!DecodeKey(hexKey, raw)) return {};
    constexpr char label[] = "TetherXDR W1 relay room";
    std::array<uint8_t, 32> digest{};
    if (!Hmac(raw.data(), static_cast<ULONG>(raw.size()), reinterpret_cast<const uint8_t*>(label), sizeof(label) - 1, digest)) return {};
    return Hex(digest.data(), 16);
}

bool WirelessCrypto::Accept(SOCKET socket, const std::string& hexKey, std::stop_token stop) {
    accepted_ = false;
    key_host_to_ipad_.clear(); key_ipad_to_host_.clear();
    if (socket == INVALID_SOCKET) return false;
    std::array<uint8_t, kKeyBytes> raw{};
    WipeArray<kKeyBytes> wipeRaw{raw};
    if (!DecodeKey(hexKey, raw)) return false;
    const ULONGLONG handshakeDeadline = GetTickCount64() + 2500;
    auto handshakeRemaining = [&]() -> DWORD {
        const ULONGLONG now = GetTickCount64();
        return now >= handshakeDeadline ? 0 : static_cast<DWORD>(handshakeDeadline - now);
    };
    std::array<uint8_t, 36> clientHello{};
    if (!ReadExactDeadline(socket, clientHello.data(), clientHello.size(), handshakeRemaining(), stop) || std::memcmp(clientHello.data(), "TXW1", 4) != 0) return false;
    std::array<uint8_t, 32> c{}, h{};
    std::memcpy(c.data(), clientHello.data() + 4, c.size());
    if (!Random(h.data(), static_cast<ULONG>(h.size()))) return false;
    std::array<uint8_t, 128> transcript{};
    constexpr char hostLabel[] = "TetherXDR W1 host proof";
    std::memcpy(transcript.data(), hostLabel, sizeof(hostLabel) - 1);
    std::memcpy(transcript.data() + sizeof(hostLabel) - 1, c.data(), c.size());
    std::memcpy(transcript.data() + sizeof(hostLabel) - 1 + c.size(), h.data(), h.size());
    std::array<uint8_t, 32> proof{};
    if (!Hmac(raw.data(), static_cast<ULONG>(raw.size()), transcript.data(),
              static_cast<ULONG>(sizeof(hostLabel) - 1 + c.size() + h.size()), proof)) return false;
    std::array<uint8_t, 68> hostHello{};
    std::memcpy(hostHello.data(), "TXW1", 4);
    std::memcpy(hostHello.data() + 4, h.data(), h.size());
    std::memcpy(hostHello.data() + 36, proof.data(), proof.size());
    if (!WriteExactDeadline(socket, hostHello.data(), hostHello.size(), handshakeRemaining(), stop)) return false;
    std::array<uint8_t, 32> peerProof{};
    if (!ReadExactDeadline(socket, peerProof.data(), peerProof.size(), handshakeRemaining(), stop)) return false;
    constexpr char ipadLabel[] = "TetherXDR W1 iPad proof";
    std::memcpy(transcript.data(), ipadLabel, sizeof(ipadLabel) - 1);
    std::memcpy(transcript.data() + sizeof(ipadLabel) - 1, c.data(), c.size());
    std::memcpy(transcript.data() + sizeof(ipadLabel) - 1 + c.size(), h.data(), h.size());
    std::array<uint8_t, 32> expected{};
    if (!Hmac(raw.data(), static_cast<ULONG>(raw.size()), transcript.data(),
              static_cast<ULONG>(sizeof(ipadLabel) - 1 + c.size() + h.size()), expected) ||
        !ConstantTimeEqual(peerProof.data(), expected.data(), expected.size())) return false;

    std::array<uint8_t, 32> hostToIpad{}, ipadToHost{};
    WipeArray<32> wipeHostKey{hostToIpad}, wipeIpadKey{ipadToHost};
    if (!Derive(raw, "TetherXDR W1 host to iPad", c, h, hostToIpad) ||
        !Derive(raw, "TetherXDR W1 iPad to host", c, h, ipadToHost)) return false;
    key_host_to_ipad_.assign(hostToIpad.begin(), hostToIpad.end());
    key_ipad_to_host_.assign(ipadToHost.begin(), ipadToHost.end());
    send_sequence_ = receive_sequence_ = 0;
    accepted_ = true;
    SecureZeroMemory(raw.data(), raw.size());
    return true;
}

bool WirelessCrypto::Send(SOCKET socket, const std::vector<uint8_t>& plaintext) {
    std::lock_guard<std::mutex> lock(send_mutex_);
    if (!accepted_ || socket == INVALID_SOCKET || plaintext.size() < kMinPlaintext ||
        plaintext.size() > kMaxPlaintext || send_sequence_ == std::numeric_limits<uint64_t>::max()) return false;
    std::array<uint8_t, 4> length{};
    StoreLe32(length.data(), static_cast<uint32_t>(plaintext.size() + kTagBytes));
    std::vector<uint8_t> sealed;
    if (!Encrypt(key_host_to_ipad_, send_sequence_, length.data(), static_cast<ULONG>(length.size()),
                 plaintext.data(), static_cast<ULONG>(plaintext.size()), sealed)) return false;
    const auto start = GetTickCount64();
    if (!WriteExact(socket, length.data(), length.size()) || !WriteExact(socket, sealed.data(), sealed.size())) {
        const auto error = WSAGetLastError();
        TXDR_LOG_WARN("Wireless record send failed: socket error " + std::to_string(error) +
                      ", " + std::to_string(sealed.size()) + " bytes, " +
                      std::to_string(GetTickCount64() - start) + " ms.");
        return false;
    }
    ++send_sequence_;
    return true;
}

bool WirelessCrypto::Receive(SOCKET socket, std::vector<uint8_t>& out) {
    std::lock_guard<std::mutex> lock(receive_mutex_);
    out.clear();
    if (!accepted_ || socket == INVALID_SOCKET || receive_sequence_ == std::numeric_limits<uint64_t>::max()) return false;
    std::array<uint8_t, 4> length{};
    if (!ReadExactDeadline(socket, length.data(), length.size(), 10000)) return false;
    const uint32_t size = LoadLe32(length.data());
    if (size < kMinPlaintext + kTagBytes || size > kMaxRecord) return false;
    std::vector<uint8_t> sealed(size);
    if (!ReadExactDeadline(socket, sealed.data(), sealed.size(), 10000)) return false;
    if (!Decrypt(key_ipad_to_host_, receive_sequence_, length.data(), static_cast<ULONG>(length.size()),
                 sealed.data(), size, out) || out.size() < kMinPlaintext || out.size() > kMaxPlaintext) {
        out.clear(); return false;
    }
    ++receive_sequence_;
    return true;
}

} // namespace tetherxdr

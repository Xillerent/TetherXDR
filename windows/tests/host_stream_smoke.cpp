// Formal-engine stream acceptance against a loopback fake iPad.
// Inert unless --run-live is explicitly supplied. It only captures an already
// active, non-primary Root\MttVDD output and never changes display topology.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "core/engine.h"
#include "core/logger.h"
#include "vdd/vdd_manager.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <climits>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <iostream>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using namespace tetherxdr;
using namespace std::chrono_literals;

namespace {
constexpr uint16_t kWidth = 2420;
constexpr uint16_t kHeight = 1668;
constexpr uint16_t kRefreshHz = 120;
constexpr auto kRunTimeout = 90s;

struct SocketGuard {
    SOCKET value = INVALID_SOCKET;
    SocketGuard() = default;
    explicit SocketGuard(SOCKET s) : value(s) {}
    ~SocketGuard() { if (value != INVALID_SOCKET) closesocket(value); }
    SocketGuard(const SocketGuard&) = delete;
    SocketGuard& operator=(const SocketGuard&) = delete;
    SOCKET release() { SOCKET s = value; value = INVALID_SOCKET; return s; }
};

struct HevcSummary { bool vps = false, sps = false, pps = false, idr = false; };

struct VideoPacket {
    VideoFrameMeta meta{};
    std::vector<uint8_t> bytes;
};

struct SessionResult {
    HelloAckPayload ack{};
    uint32_t firstFrameId = 0;
    uint32_t requestedIdrFrameId = 0;
    VideoPacket firstBase, firstChroma;
};

struct SharedState {
    std::mutex mutex;
    std::condition_variable cv;
    bool finished = false;
    std::string error;
    std::array<SessionResult, 2> sessions{};
};

struct ListenEndpoint {
    SocketGuard socket;
    uint16_t port = 0;
};

bool IsTimeoutError(int error) {
    return error == WSAETIMEDOUT || error == WSAEWOULDBLOCK;
}

bool RecvExact(SOCKET s, void* data, size_t size, const std::atomic<bool>& stop) {
    auto* out = static_cast<char*>(data);
    size_t got = 0;
    while (got < size && !stop.load()) {
        fd_set readSet;
        FD_ZERO(&readSet); FD_SET(s, &readSet);
        timeval tv{0, 500000};
        const int ready = select(0, &readSet, nullptr, nullptr, &tv);
        if (ready == 0) continue;
        if (ready == SOCKET_ERROR) return false;
        const int n = recv(s, out + got, static_cast<int>((std::min)(size - got, static_cast<size_t>(INT_MAX))), 0);
        if (n == SOCKET_ERROR && IsTimeoutError(WSAGetLastError())) continue;
        if (n <= 0) return false;
        got += static_cast<size_t>(n);
    }
    return got == size;
}

bool SendAll(SOCKET s, const void* data, size_t size) {
    const char* ptr = static_cast<const char*>(data);
    while (size) {
        const int sent = send(s, ptr, static_cast<int>((std::min)(size, static_cast<size_t>(INT_MAX))), 0);
        if (sent <= 0) return false;
        ptr += sent;
        size -= static_cast<size_t>(sent);
    }
    return true;
}

bool SendPacket(SOCKET s, PacketType type, const void* payload, uint32_t payloadSize, uint64_t seq) {
    PacketHeader hdr{};
    hdr.magic = kProtocolMagic;
    hdr.version = kProtocolVersion;
    hdr.type = static_cast<uint16_t>(type);
    hdr.payload_size = payloadSize;
    hdr.seq_id = seq;
    if (!SendAll(s, &hdr, sizeof(hdr))) return false;
    return payloadSize == 0 || SendAll(s, payload, payloadSize);
}

bool ReceivePacket(SOCKET s, PacketHeader& hdr, std::vector<uint8_t>& payload, const std::atomic<bool>& stop) {
    if (!RecvExact(s, &hdr, sizeof(hdr), stop) || hdr.magic != kProtocolMagic ||
        hdr.version != kProtocolVersion || hdr.payload_size > 64u * 1024u * 1024u) return false;
    payload.resize(hdr.payload_size);
    return payload.empty() || RecvExact(s, payload.data(), payload.size(), stop);
}

bool MakeLoopbackListener(ListenEndpoint& out) {
    SocketGuard listener(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
    if (listener.value == INVALID_SOCKET) return false;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (bind(listener.value, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 || listen(listener.value, 1) != 0) return false;
    int len = sizeof(addr);
    if (getsockname(listener.value, reinterpret_cast<sockaddr*>(&addr), &len) != 0) return false;
    out.port = ntohs(addr.sin_port);
    out.socket.value = listener.release();
    return true;
}

SOCKET AcceptLoopback(SOCKET listener, const std::atomic<bool>& stop) {
    while (!stop.load()) {
        fd_set readSet;
        FD_ZERO(&readSet); FD_SET(listener, &readSet);
        timeval tv{0, 500000};
        const int ready = select(0, &readSet, nullptr, nullptr, &tv);
        if (ready == 0) continue;
        if (ready == SOCKET_ERROR) return INVALID_SOCKET;
        SOCKET client = accept(listener, nullptr, nullptr);
        if (client != INVALID_SOCKET) {
            DWORD timeout = 1000;
            setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        }
        return client;
    }
    return INVALID_SOCKET;
}

HevcSummary ScanHevc(const std::vector<uint8_t>& bytes) {
    HevcSummary result{};
    for (size_t i = 0; i + 4 < bytes.size();) {
        size_t prefix = 0;
        if (bytes[i] == 0 && bytes[i + 1] == 0 && bytes[i + 2] == 1) prefix = 3;
        else if (bytes[i] == 0 && bytes[i + 1] == 0 && bytes[i + 2] == 0 && bytes[i + 3] == 1) prefix = 4;
        if (!prefix) { ++i; continue; }
        const size_t nal = i + prefix;
        if (nal + 1 < bytes.size()) {
            const uint8_t type = static_cast<uint8_t>((bytes[nal] >> 1) & 0x3f);
            result.vps |= type == 32;
            result.sps |= type == 33;
            result.pps |= type == 34;
            result.idr |= type == 19 || type == 20;
        }
        i = nal + 2;
    }
    return result;
}

bool HasConfigIdr(const std::vector<uint8_t>& bytes) {
    const HevcSummary nals = ScanHevc(bytes);
    return nals.vps && nals.sps && nals.pps && nals.idr;
}

bool ValidateVideo(const VideoPacket& packet, ChromaMode mode, uint32_t frameId) {
    const auto& m = packet.meta;
    if (packet.bytes.empty() || m.frame_id != frameId || m.width != kWidth ||
        m.height != (mode == ChromaMode::DualHw444ChromaUV ? kHeight * 2 : kHeight) ||
        m.codec != static_cast<uint8_t>(VideoCodec::Hevc10Bit) || m.chroma_mode != static_cast<uint8_t>(mode) ||
        m.color_space != static_cast<uint8_t>(ColorSpace::DisplayP3Sdr) ||
        !(m.flags & kVideoFlagKeyframe) || !(m.flags & kVideoFlagHasConfig)) return false;
    if (mode == ChromaMode::DualHw444BaseY && (m.flags & kVideoFlagPairEnd)) return false;
    if (mode == ChromaMode::DualHw444ChromaUV && !(m.flags & kVideoFlagPairEnd)) return false;
    return HasConfigIdr(packet.bytes);
}

bool WriteAtomically(const std::filesystem::path& path, const std::vector<uint8_t>& bytes) {
    const std::filesystem::path temp(path.wstring() + L".tmp");
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        out.flush();
        if (!out) return false;
    }
    if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temp.c_str());
        return false;
    }
    return true;
}

std::string ReadTextFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

bool HasLineValue(const std::string& text, const std::string& key, const std::string& value) {
    return text.find(key + "=" + value) != std::string::npos;
}

bool RunFfprobe(const std::filesystem::path& input, const std::filesystem::path& report,
                uint16_t expectedHeight, std::string& output) {
    std::array<wchar_t, 32768> found{};
    const DWORD pathLen = SearchPathW(nullptr, L"ffprobe.exe", nullptr,
                                      static_cast<DWORD>(found.size()), found.data(), nullptr);
    if (!pathLen || pathLen >= found.size()) {
        std::cerr << "ffprobe.exe was not found on PATH.\n";
        return false;
    }
    HANDLE log = CreateFileW(report.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
    if (log == INVALID_HANDLE_VALUE) return false;
    HANDLE inheritedLog = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), log, GetCurrentProcess(), &inheritedLog, 0, TRUE, DUPLICATE_SAME_ACCESS)) {
        CloseHandle(log);
        return false;
    }
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = inheritedLog;
    startup.hStdError = inheritedLog;
    std::wstring executable(found.data(), pathLen);
    std::wstring command = L"\"" + executable + L"\" -v error -select_streams v:0 "
        L"-show_entries stream=codec_name,width,height,pix_fmt,bits_per_raw_sample,profile "
        L"-of default=noprint_wrappers=1:nokey=0 \"" + input.wstring() + L"\"";
    std::vector<wchar_t> writable(command.begin(), command.end());
    writable.push_back(L'\0');
    PROCESS_INFORMATION process{};
    const BOOL created = CreateProcessW(executable.c_str(), writable.data(), nullptr, nullptr, TRUE,
                                        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
    CloseHandle(inheritedLog);
    CloseHandle(log);
    if (!created) return false;
    const DWORD wait = WaitForSingleObject(process.hProcess, 15000);
    if (wait != WAIT_OBJECT_0) {
        TerminateProcess(process.hProcess, 2);
        WaitForSingleObject(process.hProcess, 2000);
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        return false;
    }
    DWORD exitCode = 1;
    GetExitCodeProcess(process.hProcess, &exitCode);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    output = ReadTextFile(report);
    return exitCode == 0 && HasLineValue(output, "codec_name", "hevc") &&
           HasLineValue(output, "width", std::to_string(kWidth)) &&
           HasLineValue(output, "height", std::to_string(expectedHeight)) &&
           HasLineValue(output, "pix_fmt", "yuv420p10le");
}

bool IsNonPrimary(const MonitorTargetInfo& target) {
    POINT center{target.desktop_rect.left + (target.desktop_rect.right - target.desktop_rect.left) / 2,
                 target.desktop_rect.top + (target.desktop_rect.bottom - target.desktop_rect.top) / 2};
    HMONITOR monitor = MonitorFromPoint(center, MONITOR_DEFAULTTONULL);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    return monitor && GetMonitorInfoW(monitor, &info) && !(info.dwFlags & MONITORINFOF_PRIMARY);
}

std::string WideToUtf8(const std::wstring& value) {
    if (value.empty()) return {};
    const int count = WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (count <= 0) return {};
    std::string out(static_cast<size_t>(count), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), out.data(), count, nullptr, nullptr);
    return out;
}

void SetError(SharedState& state, std::string error) {
    std::lock_guard<std::mutex> lock(state.mutex);
    if (state.error.empty()) state.error = std::move(error);
    state.finished = true;
    state.cv.notify_all();
}

bool ReadHelloAck(SOCKET peer, SessionResult& result, const std::atomic<bool>& stop) {
    for (;;) {
        PacketHeader hdr{};
        std::vector<uint8_t> payload;
        if (!ReceivePacket(peer, hdr, payload, stop)) return false;
        const auto type = static_cast<PacketType>(hdr.type);
        if (type == PacketType::Ping) continue;
        if (type != PacketType::HelloAck || payload.size() != sizeof(HelloAckPayload)) return false;
        std::memcpy(&result.ack, payload.data(), sizeof(result.ack));
        return result.ack.stream_width == kWidth && result.ack.stream_height == kHeight &&
               result.ack.refresh_hz == kRefreshHz &&
               result.ack.codec == static_cast<uint8_t>(VideoCodec::Hevc10Bit) &&
               result.ack.chroma_mode == static_cast<uint8_t>(ChromaMode::DualHw444BaseY) &&
               result.ack.color_space == static_cast<uint8_t>(ColorSpace::DisplayP3Sdr) &&
               result.ack.audio_enabled == 0 && result.ack.transport_active == 2 &&
               result.ack.target_bitrate_kbps == 180000;
    }
}

bool ReadVideoPair(SOCKET peer, uint32_t& lastFrameId, VideoPacket& base, VideoPacket& chroma,
                   const std::atomic<bool>& stop, bool acceptPing = true) {
    std::optional<VideoPacket> pendingBase;
    for (;;) {
        PacketHeader hdr{};
        std::vector<uint8_t> payload;
        if (!ReceivePacket(peer, hdr, payload, stop)) return false;
        const auto type = static_cast<PacketType>(hdr.type);
        if (type == PacketType::Ping && acceptPing) continue;
        if (type != PacketType::VideoFrame || payload.size() < sizeof(VideoFrameMeta)) return false;
        VideoPacket frame;
        std::memcpy(&frame.meta, payload.data(), sizeof(frame.meta));
        frame.bytes.assign(payload.begin() + sizeof(VideoFrameMeta), payload.end());
        if (frame.meta.chroma_mode == static_cast<uint8_t>(ChromaMode::DualHw444BaseY)) {
            if (pendingBase) return false;
            pendingBase = std::move(frame);
            continue;
        }
        if (frame.meta.chroma_mode != static_cast<uint8_t>(ChromaMode::DualHw444ChromaUV) || !pendingBase ||
            frame.meta.frame_id != pendingBase->meta.frame_id || frame.meta.frame_id <= lastFrameId) return false;
        base = std::move(*pendingBase);
        chroma = std::move(frame);
        lastFrameId = base.meta.frame_id;
        return ValidateVideo(base, ChromaMode::DualHw444BaseY, lastFrameId) &&
               ValidateVideo(chroma, ChromaMode::DualHw444ChromaUV, lastFrameId);
    }
}

void FakeIPad(ListenEndpoint& endpoint, SharedState& state, std::atomic<bool>& stop) {
    uint64_t clientSeq = 1;
    uint32_t lastFrameId = 0;
    for (size_t sessionIndex = 0; sessionIndex < state.sessions.size() && !stop.load(); ++sessionIndex) {
        SocketGuard peer(AcceptLoopback(endpoint.socket.value, stop));
        if (peer.value == INVALID_SOCKET) { SetError(state, "loopback listener did not accept the engine connection"); return; }
        HelloReqPayload hello{};
        hello.native_width = kWidth; hello.native_height = kHeight; hello.max_refresh_hz = kRefreshHz;
        hello.scale_x100 = 200; hello.capability_flags = 0x3f;
        std::memcpy(hello.device_name, "Loopback fake iPad", sizeof("Loopback fake iPad"));
        if (!SendPacket(peer.value, PacketType::HelloReq, &hello, sizeof(hello), clientSeq++)) {
            SetError(state, "could not send loopback HelloReq"); return;
        }

        SessionResult& result = state.sessions[sessionIndex];
        if (!ReadHelloAck(peer.value, result, stop)) {
            SetError(state, "HelloAck fields did not match the configured dual HEVC WiredNic session"); return;
        }
        if (!ReadVideoPair(peer.value, lastFrameId, result.firstBase, result.firstChroma, stop)) {
            SetError(state, "first encoded frame was not a valid paired HEVC10 keyframe with VPS/SPS/PPS"); return;
        }
        result.firstFrameId = lastFrameId;

        if (sessionIndex == 0) {
            // Request another IDR while the captured virtual desktop is idle.
            if (!SendPacket(peer.value, PacketType::KeyframeReq, nullptr, 0, clientSeq++)) {
                SetError(state, "could not send KeyframeReq"); return;
            }
            VideoPacket base, chroma;
            if (!ReadVideoPair(peer.value, lastFrameId, base, chroma, stop)) {
                SetError(state, "KeyframeReq did not produce a paired HEVC IDR with VPS/SPS/PPS on the static desktop"); return;
            }
            result.requestedIdrFrameId = lastFrameId;
            shutdown(peer.value, SD_BOTH);
        } else {
            shutdown(peer.value, SD_BOTH);
        }
    }
    std::lock_guard<std::mutex> lock(state.mutex);
    state.finished = true;
    state.cv.notify_all();
}

bool ParseArgs(int argc, wchar_t** argv, std::filesystem::path& outputDir) {
    if (argc < 2 || std::wstring(argv[1]) != L"--run-live") return false;
    if (argc == 2) {
        outputDir = L"windows/out/verification/host-stream";
        return true;
    }
    if (argc == 4 && std::wstring(argv[2]) == L"--out") {
        outputDir = argv[3];
        return true;
    }
    return false;
}

bool RunLive(const std::filesystem::path& outputDir) {
    SetProcessDPIAware();
    std::error_code ec;
    std::filesystem::create_directories(outputDir, ec);
    if (ec) {
        std::cerr << "Could not create output directory: " << outputDir.string() << '\n';
        return false;
    }
    Logger::Instance().Init((outputDir / L"host_stream_engine.log").wstring());
    VddManager vdd;
    if (!vdd.IsDriverInstalled()) {
        std::wcerr << L"Exact Root\\MttVDD device is not present.\n";
        return false;
    }
    const MonitorTargetInfo target = vdd.FindVirtualMonitor();
    if (!target.found || target.width != kWidth || target.height != kHeight || target.refresh_hz != kRefreshHz ||
        !IsNonPrimary(target)) {
        std::wcerr << L"Refusing run: an already active, non-primary Root\\MttVDD output at 2420x1668@120Hz is required.\n";
        return false;
    }

    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        std::cerr << "WSAStartup failed.\n";
        return false;
    }
    struct WinsockCleanup { ~WinsockCleanup() { WSACleanup(); } } cleanupWinsock;

    ListenEndpoint endpoint;
    if (!MakeLoopbackListener(endpoint)) {
        std::cerr << "Could not create a random-port listener bound only to 127.0.0.1.\n";
        return false;
    }
    AppConfig config{};
    config.width = kWidth; config.height = kHeight; config.refresh_hz = kRefreshHz;
    config.codec = VideoCodec::Hevc10Bit;
    config.chroma_mode = ChromaMode::DualHw444BaseY;
    config.color_space = ColorSpace::DisplayP3Sdr;
    config.transport_mode = TransportMode::WiredNic;
    config.wired_nic_ip = "127.0.0.1";
    config.wired_auto_port = false;
    config.wired_preferred_port = endpoint.port;
    config.audio_enabled = false;
    config.auto_vdd_manage = false;
    config.pen_input_enabled = false;
    config.touch_input_enabled = false;

    SharedState state;
    std::atomic<bool> stop{false};
    std::thread peerThread(FakeIPad, std::ref(endpoint), std::ref(state), std::ref(stop));
    TetherEngine engine;
    engine.UpdateConfig(config);
    if (!engine.Start()) {
        stop.store(true);
        if (peerThread.joinable()) peerThread.join();
        std::cerr << "TetherEngine::Start failed.\n";
        return false;
    }
    bool completed = false;
    {
        std::unique_lock<std::mutex> lock(state.mutex);
        completed = state.cv.wait_for(lock, kRunTimeout, [&] { return state.finished; });
    }
    stop.store(true);
    if (!completed) {
        SetError(state, "timed out waiting for first frame, KeyframeReq response, and reconnect frame");
    }
    engine.Stop();
    if (peerThread.joinable()) peerThread.join();

    const SessionResult first = state.sessions[0];
    const SessionResult second = state.sessions[1];
    const bool filesOk = !first.firstBase.bytes.empty() && !first.firstChroma.bytes.empty() &&
        WriteAtomically(outputDir / L"host_stream_base.hevc", first.firstBase.bytes) &&
        WriteAtomically(outputDir / L"host_stream_chroma.hevc", first.firstChroma.bytes);
    std::string baseProbe, chromaProbe;
    const bool ffprobeOk = filesOk &&
        RunFfprobe(outputDir / L"host_stream_base.hevc", outputDir / L"ffprobe_base.txt", kHeight, baseProbe) &&
        RunFfprobe(outputDir / L"host_stream_chroma.hevc", outputDir / L"ffprobe_chroma.txt", kHeight * 2, chromaProbe);
    {
        std::ofstream report(outputDir / L"host_stream_report.txt", std::ios::trunc);
        report << "active MttVDD=" << WideToUtf8(target.friendly_name) << '\n'
               << "transport=loopback WiredNic port=" << endpoint.port << '\n'
               << "config=" << kWidth << 'x' << kHeight << '@' << kRefreshHz << " HEVC10 dual444 audio=off input=off auto_vdd_manage=off\n"
               << "first_frame_id=" << first.firstFrameId << '\n'
               << "requested_idr_frame_id=" << first.requestedIdrFrameId << '\n'
               << "reconnect_frame_id=" << second.firstFrameId << '\n'
               << "base_bytes=" << first.firstBase.bytes.size() << '\n'
               << "chroma_bytes=" << first.firstChroma.bytes.size() << '\n'
               << "ffprobe_base_valid_10bit=" << (baseProbe.find("pix_fmt=yuv420p10le") != std::string::npos ? "yes" : "no") << '\n'
               << "ffprobe_chroma_valid_10bit=" << (chromaProbe.find("pix_fmt=yuv420p10le") != std::string::npos ? "yes" : "no") << '\n'
               << "ffprobe_command=-v error -select_streams v:0 -show_entries stream=codec_name,width,height,pix_fmt,bits_per_raw_sample,profile -of default=noprint_wrappers=1:nokey=0\n";
    }
    std::string error;
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        error = state.error;
    }
    if (!error.empty()) std::cerr << "host stream smoke failed: " << error << '\n';
    if (!filesOk) std::cerr << "Could not write the captured HEVC elementary streams.\n";
    if (filesOk && !ffprobeOk) std::cerr << "ffprobe did not confirm HEVC 10-bit dimensions/pixel format for both planes.\n";
    return error.empty() && filesOk && ffprobeOk && first.firstFrameId == 1 && first.requestedIdrFrameId > first.firstFrameId &&
           second.firstFrameId > first.requestedIdrFrameId;
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    std::filesystem::path outputDir;
    if (!ParseArgs(argc, argv, outputDir)) {
        std::wcerr << L"Inert by default. Usage: host_stream_smoke.exe --run-live [--out <directory>]\n";
        return 2;
    }
    const bool passed = RunLive(outputDir);
    std::wcout << (passed ? L"Formal host stream smoke PASSED.\n" : L"Formal host stream smoke FAILED.\n");
    return passed ? 0 : 1;
}

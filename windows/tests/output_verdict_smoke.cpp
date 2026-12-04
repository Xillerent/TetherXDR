#include "output_verdict.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>

using namespace tetherxdr;

static_assert(offsetof(ClientStatsPayload, output_flags) == 22, "24-byte legacy stats keeps output flags in its prefix");

static OutputVerdict Judge(uint16_t refresh = 120, float hostFps = 120.0f, float clientFps = 120.0f,
                           bool hasStats = true, bool metadata = true, uint8_t rateState = 0,
                           uint32_t rateMbps = 0, uint16_t streamWidth = 1668, uint16_t streamHeight = 2420,
                           uint8_t color = static_cast<uint8_t>(ColorSpace::DisplayP3Sdr),
                           uint8_t chroma = static_cast<uint8_t>(ChromaMode::DualHw444BaseY)) {
    return ComputeOutputVerdict(streamWidth, streamHeight, 2420, 1668, refresh,
        static_cast<uint8_t>(VideoCodec::Hevc10Bit), color, chroma, hostFps, clientFps, hasStats,
        1668, 2420, kClientOutputDecoded10Bit | kClientOutputP3Metadata | kClientOutputChroma444,
        metadata, rateState, rateMbps, 180000);
}

static bool Expect(const char* name, OutputVerdict actual, OutputVerdictState state, uint16_t reasonMask = 0) {
    if (actual.state != state || (reasonMask && (actual.reasons & reasonMask) != reasonMask)) {
        std::cerr << name << " failed: state=" << static_cast<unsigned>(actual.state)
                  << " reasons=" << actual.reasons << '\n';
        return false;
    }
    std::cout << name << " passed\n";
    return true;
}

int main() {
    bool ok = true;
    const std::array<uint8_t, 24> legacyStats{};
    const bool legacyAccepted = legacyStats.size() >= offsetof(ClientStatsPayload, output_flags);
    const bool legacyHasOutputMetadata = legacyStats.size() >= sizeof(ClientStatsPayload);
    if (!legacyAccepted || legacyHasOutputMetadata) {
        std::cerr << "legacy 24-byte ClientStats compatibility failed\n";
        ok = false;
    } else {
        std::cout << "legacy 24-byte ClientStats compatibility passed\n";
    }
    ok &= Expect("full with unknown cable/link", Judge(), OutputVerdictState::Full);
    // An old 24-byte ClientStats has FPS but no output flags/dimensions. A known
    // low stream cadence still proves a limitation instead of masking it as unknown.
    ok &= Expect("legacy 24-byte stats plus known 60Hz", Judge(60, 120, 120, true, false),
                 OutputVerdictState::Limited, kVerdictRefresh);
    ok &= Expect("legacy 24-byte stats plus known low resolution", Judge(120, 120, 120, true, false, 0, 0, 1920, 1080),
                 OutputVerdictState::Limited, kVerdictResolution);
    ok &= Expect("known Rec.709 mode is limited", Judge(120, 120, 120, true, false, 0, 0, 1668, 2420,
                 static_cast<uint8_t>(ColorSpace::SrgbRec709)), OutputVerdictState::Limited, kVerdictGamut);
    ok &= Expect("known 4:2:0 mode is limited", Judge(120, 120, 120, true, false, 0, 0, 1668, 2420,
                 static_cast<uint8_t>(ColorSpace::DisplayP3Sdr), static_cast<uint8_t>(ChromaMode::Yuv420)),
                 OutputVerdictState::Limited, kVerdictChroma);
    ok &= Expect("legacy 24-byte stats at full config", Judge(120, 120, 120, true, false),
                 OutputVerdictState::Insufficient);
    ok &= Expect("measured client FPS low", Judge(120, 120, 83), OutputVerdictState::Limited, kVerdictClientFps);
    ok &= Expect("exact negotiated rate below target", Judge(120, 120, 120, true, true, 1, 100),
                 OutputVerdictState::Limited, kVerdictLinkRate);
    ok &= Expect("host FPS unavailable", Judge(120, 0), OutputVerdictState::Insufficient);
    return ok ? 0 : 1;
}

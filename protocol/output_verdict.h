#pragma once

#include "tetherxdr_protocol.h"
#include <cstdint>

namespace tetherxdr {

struct OutputVerdict {
    OutputVerdictState state = OutputVerdictState::Insufficient;
    uint16_t reasons = 0;
};

inline OutputVerdict ComputeOutputVerdict(
    uint16_t streamWidth, uint16_t streamHeight,
    uint16_t nativeWidth, uint16_t nativeHeight, uint16_t refreshHz,
    uint8_t codec, uint8_t colorSpace, uint8_t chromaMode,
    float hostFps, float clientFps, bool hasClientStats,
    uint16_t decodedWidth, uint16_t decodedHeight, uint16_t outputFlags,
    bool hasOutputMetadata, uint8_t negotiatedRateState,
    uint32_t negotiatedRateMbps, uint32_t targetBitrateKbps) {
    OutputVerdict out{};
    const bool nativeKnown = nativeWidth > 0 && nativeHeight > 0;
    const bool depthCodec = codec == static_cast<uint8_t>(VideoCodec::Hevc10Bit) ||
                            codec == static_cast<uint8_t>(VideoCodec::Av110Bit);
    const bool wideGamut = colorSpace == static_cast<uint8_t>(ColorSpace::DisplayP3Sdr) ||
                           colorSpace == static_cast<uint8_t>(ColorSpace::Bt2020PqHdr10);

    const auto longSide = [](uint16_t w, uint16_t h) { return w > h ? w : h; };
    const auto shortSide = [](uint16_t w, uint16_t h) { return w < h ? w : h; };
    if (nativeKnown && (longSide(streamWidth, streamHeight) != longSide(nativeWidth, nativeHeight) ||
                        shortSide(streamWidth, streamHeight) != shortSide(nativeWidth, nativeHeight))) out.reasons |= kVerdictResolution;
    if (refreshHz != 120) out.reasons |= kVerdictRefresh;
    if (hostFps > 0.0f && hostFps < 114.0f) out.reasons |= kVerdictHostFps;
    if (hasClientStats && clientFps > 0.0f && clientFps < 114.0f) out.reasons |= kVerdictClientFps;
    if (!depthCodec) out.reasons |= kVerdictBitDepth;
    if (!wideGamut) out.reasons |= kVerdictGamut;
    if (chromaMode != static_cast<uint8_t>(ChromaMode::DualHw444BaseY)) out.reasons |= kVerdictChroma;
    // Only an exact negotiated rate can establish a rate limitation. A cable
    // capability that was not identified is deliberately not part of this test.
    if (negotiatedRateState == 1 && negotiatedRateMbps > 0 &&
        static_cast<uint64_t>(negotiatedRateMbps) * 1000u < targetBitrateKbps) out.reasons |= kVerdictLinkRate;

    if (hasOutputMetadata) {
        if (nativeKnown && (longSide(decodedWidth, decodedHeight) != longSide(nativeWidth, nativeHeight) ||
                            shortSide(decodedWidth, decodedHeight) != shortSide(nativeWidth, nativeHeight))) out.reasons |= kVerdictResolution;
        if ((outputFlags & kClientOutputDecoded10Bit) == 0) out.reasons |= kVerdictBitDepth;
        if ((outputFlags & kClientOutputP3Metadata) == 0) out.reasons |= kVerdictGamut;
        if ((outputFlags & kClientOutputChroma444) == 0) out.reasons |= kVerdictChroma;
    }

    if (out.reasons != 0) {
        out.state = OutputVerdictState::Limited;
        return out;
    }

    // Full requires measured output FPS plus actual decoded-buffer dimensions
    // and decoder/metadata/chroma evidence. Legacy 24-byte ClientStats lacks it.
    const bool completeEvidence = nativeKnown && hostFps >= 114.0f && hasClientStats &&
        clientFps >= 114.0f && hasOutputMetadata && decodedWidth > 0 && decodedHeight > 0;
    out.state = completeEvidence ? OutputVerdictState::Full : OutputVerdictState::Insufficient;
    return out;
}

} // namespace tetherxdr

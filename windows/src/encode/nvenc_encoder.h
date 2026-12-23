#pragma once

#include <d3d11.h>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace tetherxdr {

struct DualEncodedResult {
    std::vector<uint8_t> base_bitstream;
    std::vector<uint8_t> chroma_bitstream;
    bool is_keyframe = false;
    uint32_t encode_us = 0;
};

class NvencSession;

class DualNvEncEngine {
public:
    DualNvEncEngine();
    ~DualNvEncEngine();
    DualNvEncEngine(const DualNvEncEngine&) = delete;
    DualNvEncEngine& operator=(const DualNvEncEngine&) = delete;

    bool Initialize(ID3D11Device* device, uint16_t width, uint16_t height,
                    uint16_t refreshHz, uint32_t bitrateKbps, bool dual444,
                    bool sdrH264 = false, bool preferFastPreset = false, uint8_t colorQuality = 0);
    void Shutdown();
    bool EncodeFrame(ID3D11Texture2D* baseTexture, ID3D11Texture2D* chromaP010,
                     bool forceIdr, DualEncodedResult& result);
    bool SetBitrateKbps(uint32_t bitrateKbps);
    uint32_t BitrateKbps() const { return bitrate_kbps_; }
    const std::string& LastError() const { return last_error_; }

private:
    std::unique_ptr<NvencSession> base_;
    std::unique_ptr<NvencSession> chroma_;
    uint16_t width_ = 0;
    uint16_t height_ = 0;
    uint16_t refresh_hz_ = 0;
    uint32_t bitrate_kbps_ = 0;
    uint64_t frame_index_ = 0;
    bool dual_ = false;
    std::string last_error_;
};

} // namespace tetherxdr

#include "encode/nvenc_encoder.h"
#include "encode/nvenc_bitrate.h"

#include <windows.h>
#include <wrl/client.h>
#include <ffnvcodec/nvEncodeAPI.h>
#include <algorithm>
#include <chrono>
#include <sstream>

namespace tetherxdr {
namespace {
using Clock = std::chrono::steady_clock;

std::string StatusText(NVENCSTATUS status) {
    return "NVENC status " + std::to_string(static_cast<int>(status));
}

bool Check(NVENCSTATUS s, std::string& error, const char* operation) {
    if (s == NV_ENC_SUCCESS) return true;
    error = std::string(operation) + " failed: " + StatusText(s);
    return false;
}

bool IsRateRejection(NVENCSTATUS status) {
    return status == NV_ENC_ERR_INVALID_PARAM || status == NV_ENC_ERR_UNSUPPORTED_PARAM;
}

struct ApiHolder {
    HMODULE module = nullptr;
    NV_ENCODE_API_FUNCTION_LIST api{};
    bool Load(std::string& error) {
        module = LoadLibraryExW(L"nvEncodeAPI64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module) {
            error = "NVIDIA NVENC runtime nvEncodeAPI64.dll is unavailable (install/update the NVIDIA driver).";
            return false;
        }
        using CreateInstanceFn = NVENCSTATUS (NVENCAPI*)(NV_ENCODE_API_FUNCTION_LIST*);
        auto create = reinterpret_cast<CreateInstanceFn>(GetProcAddress(module, "NvEncodeAPICreateInstance"));
        if (!create) {
            error = "NVENC runtime does not export NvEncodeAPICreateInstance.";
            FreeLibrary(module);
            module = nullptr;
            return false;
        }
        api.version = NV_ENCODE_API_FUNCTION_LIST_VER;
        if (!Check(create(&api), error, "NvEncodeAPICreateInstance")) {
            FreeLibrary(module);
            module = nullptr;
            api = {};
            return false;
        }
        return true;
    }
    ~ApiHolder() { if (module) FreeLibrary(module); }
};
}

class NvencSession {
public:
    ~NvencSession() { Close(); }
    bool RateRejected() const { return rate_rejected_; }
    uint32_t BitrateBps() const { return config_.rcParams.averageBitRate; }

    bool Open(ApiHolder* sharedApi, ID3D11Device* device, uint32_t width, uint32_t height,
              uint32_t fps, uint32_t bitrate, GUID presetGuid, bool sdrH264, uint8_t colorQuality,
              std::string& error) {
        api_ = sharedApi;
        sdr_h264_ = sdrH264;
        NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS open{};
        open.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
        open.deviceType = NV_ENC_DEVICE_TYPE_DIRECTX;
        open.device = device;
        open.apiVersion = NVENCAPI_VERSION;
        if (!Check(api_->api.nvEncOpenEncodeSessionEx(&open, &encoder_), error, "nvEncOpenEncodeSessionEx")) return false;

        NV_ENC_PRESET_CONFIG preset{};
        preset.version = NV_ENC_PRESET_CONFIG_VER;
        preset.presetCfg.version = NV_ENC_CONFIG_VER;
        const GUID codecGuid = sdr_h264_ ? NV_ENC_CODEC_H264_GUID : NV_ENC_CODEC_HEVC_GUID;
        if (!Check(api_->api.nvEncGetEncodePresetConfigEx(encoder_, codecGuid,
                    presetGuid, NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY, &preset), error,
                    "nvEncGetEncodePresetConfigEx")) return false;
        NV_ENC_CONFIG config = preset.presetCfg;
        config.profileGUID = sdr_h264_ ? NV_ENC_H264_PROFILE_BASELINE_GUID : NV_ENC_HEVC_PROFILE_MAIN10_GUID;
        config.gopLength = NVENC_INFINITE_GOPLENGTH;
        config.frameIntervalP = 1;
        config.rcParams.rateControlMode = NV_ENC_PARAMS_RC_CBR;
        config.rcParams.averageBitRate = bitrate;
        config.rcParams.maxBitRate = config.rcParams.averageBitRate;
        config.rcParams.enableLookahead = 0;
        config.rcParams.enableAQ = sdr_h264_;
        if (sdr_h264_) {
            // Give smooth regions more bits so small color steps survive compression.
            config.rcParams.aqStrength = colorQuality >= 2 ? 12 : colorQuality == 1 ? 10 : 6;
            if (bitrate < 1000000 || fps > 60 || width > 1920 || height > 1080) {
                // Keep high-refresh and low-bandwidth streams from overspending the packet budget.
                // At 120 Hz give text, gradients and IDRs up to 25 ms of
                // headroom instead of forcing each frame into 8 ms.
                const uint32_t frameBudget = config.rcParams.averageBitRate / std::min<uint32_t>(fps, 40);
                config.rcParams.vbvBufferSize = frameBudget;
                config.rcParams.vbvInitialDelay = config.rcParams.vbvBufferSize;
                config.rcParams.strictGOPTarget = 1;
            }
            auto& h264 = config.encodeCodecConfig.h264Config;
            // Let the driver select a level consistent with resolution, fps and bitrate.
            h264.level = NV_ENC_LEVEL_AUTOSELECT;
            h264.repeatSPSPPS = 1;
            h264.chromaFormatIDC = 1;
            h264.inputBitDepth = NV_ENC_BIT_DEPTH_8;
            h264.outputBitDepth = NV_ENC_BIT_DEPTH_8;
            h264.idrPeriod = NVENC_INFINITE_GOPLENGTH;
            h264.h264VUIParameters.videoSignalTypePresentFlag = 1;
            h264.h264VUIParameters.videoFormat = NV_ENC_VUI_VIDEO_FORMAT_COMPONENT;
            h264.h264VUIParameters.videoFullRangeFlag = 0;
            h264.h264VUIParameters.colourDescriptionPresentFlag = 1;
            h264.h264VUIParameters.colourPrimaries = NV_ENC_VUI_COLOR_PRIMARIES_BT709;
            h264.h264VUIParameters.transferCharacteristics = NV_ENC_VUI_TRANSFER_CHARACTERISTIC_BT709;
            h264.h264VUIParameters.colourMatrix = NV_ENC_VUI_MATRIX_COEFFS_BT709;
        } else {
            config.encodeCodecConfig.hevcConfig.repeatSPSPPS = 1;
            config.encodeCodecConfig.hevcConfig.chromaFormatIDC = 1;
            config.encodeCodecConfig.hevcConfig.inputBitDepth = NV_ENC_BIT_DEPTH_10;
            config.encodeCodecConfig.hevcConfig.outputBitDepth = NV_ENC_BIT_DEPTH_10;
            config.encodeCodecConfig.hevcConfig.idrPeriod = NVENC_INFINITE_GOPLENGTH;
        }

        NV_ENC_INITIALIZE_PARAMS init{};
        init.version = NV_ENC_INITIALIZE_PARAMS_VER;
        init.encodeGUID = codecGuid;
        init.presetGUID = presetGuid;
        init.encodeWidth = width; init.encodeHeight = height;
        init.darWidth = width; init.darHeight = height;
        init.frameRateNum = fps; init.frameRateDen = 1;
        init.enablePTD = 1; init.enableEncodeAsync = 0;
        init.tuningInfo = NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY;
        init.encodeConfig = &config;
        const NVENCSTATUS initStatus = api_->api.nvEncInitializeEncoder(encoder_, &init);
        rate_rejected_ = IsRateRejection(initStatus);
        if (!Check(initStatus, error, "nvEncInitializeEncoder")) return false;
        config_ = config;
        init_ = init;
        init_.encodeConfig = nullptr;

        NV_ENC_CREATE_BITSTREAM_BUFFER create{};
        create.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
        if (!Check(api_->api.nvEncCreateBitstreamBuffer(encoder_, &create), error, "nvEncCreateBitstreamBuffer")) return false;
        bitstream_ = create.bitstreamBuffer;
        width_ = width; height_ = height;
        // WebRTC receivers request an IDR when decoder recovery is needed.
        // A timer-driven, whole-frame quality reset makes smooth colors jump.
        gop_ = sdr_h264_ ? 0 : std::max<uint32_t>(fps * 2u, 1u);
        return true;
    }

    bool ReconfigureBitrate(uint32_t bitrate, std::string& error) {
        rate_rejected_ = false;
        if (!encoder_ || submission_pending_) { error = "NVENC bitrate change requires an idle initialized session."; return false; }
        NV_ENC_CONFIG config = config_;
        config.rcParams.averageBitRate = bitrate;
        config.rcParams.maxBitRate = config.rcParams.averageBitRate;
        // Keep the low-latency bounded VBV bound after a congestion cut.
        // Leaving the original buffer in place permits bursts at the old rate.
        if (sdr_h264_ && config.rcParams.strictGOPTarget && init_.frameRateNum) {
            const uint32_t frameBudget = config.rcParams.averageBitRate / std::min<uint32_t>(init_.frameRateNum, 40);
            config.rcParams.vbvBufferSize = frameBudget;
            config.rcParams.vbvInitialDelay = frameBudget;
        }
        NV_ENC_INITIALIZE_PARAMS init = init_;
        init.encodeConfig = &config;
        NV_ENC_RECONFIGURE_PARAMS params{};
        params.version = NV_ENC_RECONFIGURE_PARAMS_VER;
        params.reInitEncodeParams = init;
        const NVENCSTATUS status = api_->api.nvEncReconfigureEncoder(encoder_, &params);
        rate_rejected_ = IsRateRejection(status);
        if (!Check(status, error, "nvEncReconfigureEncoder")) return false;
        config_ = config;
        return true;
    }

    bool Encode(ID3D11Texture2D* texture, bool forceIdr, uint64_t frameIndex,
                std::vector<uint8_t>& bytes, bool& keyframe, std::string& error) {
        if (!Submit(texture, forceIdr, frameIndex, error)) return false;
        return Complete(bytes, keyframe, error);
    }

    // Submit keeps the mapped input alive until Complete has locked the output.
    // This lets dual-stream mode queue both independent sessions before waiting
    // for either bitstream, while retaining synchronous NVENC semantics.
    bool Submit(ID3D11Texture2D* texture, bool forceIdr, uint64_t frameIndex,
                std::string& error) {
        if (submission_pending_) { error = "NVENC session already has an outstanding frame."; return false; }
        if (!texture || !encoder_) { error = "Encode called with no texture or initialized NVENC session."; return false; }
        D3D11_TEXTURE2D_DESC desc{}; texture->GetDesc(&desc);
        const DXGI_FORMAT expectedFormat = sdr_h264_ ? DXGI_FORMAT_NV12 : DXGI_FORMAT_P010;
        const NV_ENC_BUFFER_FORMAT bufferFormat = sdr_h264_ ? NV_ENC_BUFFER_FORMAT_NV12 : NV_ENC_BUFFER_FORMAT_YUV420_10BIT;
        if (desc.Width != width_ || desc.Height != height_ || desc.Format != expectedFormat) {
            error = sdr_h264_ ? "NVENC H.264 input must be NV12 and match the configured dimensions."
                               : "NVENC HEVC input texture must be P010 and match the configured dimensions.";
            return false;
        }

        if (registered_texture_.Get() != texture) {
            if (registered_resource_) {
                if (!Check(api_->api.nvEncUnregisterResource(encoder_, registered_resource_), error,
                           "nvEncUnregisterResource")) return false;
                registered_resource_ = nullptr;
                registered_texture_.Reset();
            }
            NV_ENC_REGISTER_RESOURCE reg{};
            reg.version = NV_ENC_REGISTER_RESOURCE_VER;
            reg.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_DIRECTX;
            reg.width = width_; reg.height = height_;
            reg.resourceToRegister = texture;
            reg.bufferFormat = bufferFormat;
            if (!Check(api_->api.nvEncRegisterResource(encoder_, &reg), error, "nvEncRegisterResource")) return false;
            registered_resource_ = reg.registeredResource;
            registered_texture_ = texture;
        }

        NV_ENC_MAP_INPUT_RESOURCE map{};
        map.version = NV_ENC_MAP_INPUT_RESOURCE_VER;
        map.registeredResource = registered_resource_;
        if (!Check(api_->api.nvEncMapInputResource(encoder_, &map), error, "nvEncMapInputResource")) return false;
        NV_ENC_PIC_PARAMS pic{};
        pic.version = NV_ENC_PIC_PARAMS_VER;
        pic.inputWidth = width_; pic.inputHeight = height_;
        pic.inputBuffer = map.mappedResource;
        pic.bufferFmt = bufferFormat;
        pic.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
        pic.outputBitstream = bitstream_;
        pic.frameIdx = static_cast<uint32_t>(frameIndex);
        pic.inputTimeStamp = frameIndex;
        if (forceIdr || frameIndex == 0 || (gop_ != 0 && frameIndex % gop_ == 0))
            pic.encodePicFlags = NV_ENC_PIC_FLAG_FORCEIDR | NV_ENC_PIC_FLAG_OUTPUT_SPSPPS;
        NVENCSTATUS status = api_->api.nvEncEncodePicture(encoder_, &pic);
        if (status != NV_ENC_SUCCESS) {
            error = "nvEncEncodePicture failed: " + StatusText(status);
            api_->api.nvEncUnmapInputResource(encoder_, map.mappedResource);
            return false;
        }
        mapped_resource_ = map.mappedResource;
        submission_pending_ = true;
        return true;
    }

    bool Complete(std::vector<uint8_t>& bytes, bool& keyframe, std::string& error) {
        if (!submission_pending_) { error = "NVENC session has no outstanding frame to complete."; return false; }
        NV_ENC_LOCK_BITSTREAM lock{};
        lock.version = NV_ENC_LOCK_BITSTREAM_VER;
        lock.outputBitstream = bitstream_;
        lock.doNotWait = 0;
        NVENCSTATUS status = api_->api.nvEncLockBitstream(encoder_, &lock);
        if (!Check(status, error, "nvEncLockBitstream")) {
            api_->api.nvEncUnmapInputResource(encoder_, mapped_resource_);
            mapped_resource_ = nullptr;
            submission_pending_ = false;
            return false;
        }
        const auto* data = static_cast<const uint8_t*>(lock.bitstreamBufferPtr);
        bytes.assign(data, data + lock.bitstreamSizeInBytes);
        keyframe = lock.pictureType == NV_ENC_PIC_TYPE_IDR;
        const bool unlocked = Check(api_->api.nvEncUnlockBitstream(encoder_, bitstream_), error, "nvEncUnlockBitstream");
        const bool unmapped = Check(api_->api.nvEncUnmapInputResource(encoder_, mapped_resource_), error,
                                    "nvEncUnmapInputResource");
        mapped_resource_ = nullptr;
        submission_pending_ = false;
        return unlocked && unmapped;
    }

    void Close() {
        if (encoder_ && api_) {
            if (submission_pending_) {
                NV_ENC_LOCK_BITSTREAM lock{};
                lock.version = NV_ENC_LOCK_BITSTREAM_VER;
                lock.outputBitstream = bitstream_;
                lock.doNotWait = 0;
                if (api_->api.nvEncLockBitstream(encoder_, &lock) == NV_ENC_SUCCESS)
                    api_->api.nvEncUnlockBitstream(encoder_, bitstream_);
                if (mapped_resource_) api_->api.nvEncUnmapInputResource(encoder_, mapped_resource_);
            }
            if (registered_resource_) api_->api.nvEncUnregisterResource(encoder_, registered_resource_);
            if (bitstream_) api_->api.nvEncDestroyBitstreamBuffer(encoder_, bitstream_);
            api_->api.nvEncDestroyEncoder(encoder_);
        }
        registered_texture_.Reset();
        registered_resource_ = nullptr; mapped_resource_ = nullptr; submission_pending_ = false;
        bitstream_ = nullptr; encoder_ = nullptr; api_ = nullptr;
    }

private:
    ApiHolder* api_ = nullptr;
    void* encoder_ = nullptr;
    NV_ENC_OUTPUT_PTR bitstream_ = nullptr;
    NV_ENC_REGISTERED_PTR registered_resource_ = nullptr;
    NV_ENC_INPUT_PTR mapped_resource_ = nullptr;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> registered_texture_;
    bool submission_pending_ = false;
    bool rate_rejected_ = false;
    bool sdr_h264_ = false;
    uint32_t width_ = 0, height_ = 0, gop_ = 240;
    NV_ENC_CONFIG config_{};
    NV_ENC_INITIALIZE_PARAMS init_{};
};

DualNvEncEngine::DualNvEncEngine() = default;
DualNvEncEngine::~DualNvEncEngine() { Shutdown(); }

bool DualNvEncEngine::Initialize(ID3D11Device* device, uint16_t width, uint16_t height,
                                 uint16_t refreshHz, uint32_t bitrateKbps, bool dual444,
                                 bool sdrH264, bool preferFastPreset, uint8_t colorQuality) {
    Shutdown(); last_error_.clear();
    if (!device || !width || !height || !refreshHz || !bitrateKbps) {
        last_error_ = "NVENC initialization requires a D3D11 device, nonzero dimensions, refresh rate, and bitrate.";
        return false;
    }
    if (sdrH264 && dual444) {
        last_error_ = "SDR H.264 uses a single NV12 stream and cannot enable dual 4:4:4.";
        return false;
    }
    // Own the API module for the lifetime of both sessions. The static is intentionally
    // process-lived because session objects hold its function table.
    // Keep the module loaded until process exit. Windows releases it without
    // invoking FreeLibrary from a static destructor under the loader lock.
    static ApiHolder* const apiHolder = new ApiHolder();
    auto& api = *apiHolder;
    if (!api.module && !api.Load(last_error_)) return false;
    // P2 leaves time for capture and TCP delivery within a high-refresh wireless frame.
    // P1 favors throughput for the two-session 4:4:4 path at high refresh.
    GUID presetGuid = preferFastPreset ? NV_ENC_PRESET_P2_GUID : NV_ENC_PRESET_P4_GUID;
    if (dual444 && refreshHz >= 100) {
        presetGuid = NV_ENC_PRESET_P1_GUID;
        // Allows an apples-to-apples P4/P1 live comparison without changing
        // resolution, color, bitrate, or the selected 4:4:4 mode.
        wchar_t presetOverride[16]{};
        const DWORD chars = GetEnvironmentVariableW(L"TETHERXDR_NVENC_DUAL120_PRESET",
                                                     presetOverride, ARRAYSIZE(presetOverride));
        if (chars > 0 && chars < ARRAYSIZE(presetOverride) && _wcsicmp(presetOverride, L"P4") == 0)
            presetGuid = NV_ENC_PRESET_P4_GUID;
    }
    auto allocation = AllocateNvencBitrate(bitrateKbps, dual444);
    for (;;) {
        base_ = std::make_unique<NvencSession>();
        bool opened = base_->Open(&api, device, width, height, refreshHz, allocation.base_bps,
                                  presetGuid, sdrH264, colorQuality, last_error_);
        bool rejected = !opened && base_->RateRejected();
        if (opened && dual444) {
            chroma_ = std::make_unique<NvencSession>();
            opened = chroma_->Open(&api, device, width, static_cast<uint32_t>(height) * 2u,
                                   refreshHz, allocation.chroma_bps, presetGuid, false, false, last_error_);
            rejected = !opened && chroma_->RateRejected();
        }
        if (opened) break;
        chroma_.reset(); base_.reset();
        if (!rejected || allocation.total_kbps <= kNvencMinTotalKbps) { Shutdown(); return false; }
        allocation = AllocateNvencBitrate(allocation.total_kbps / 2u, dual444);
    }
    last_error_.clear();
    width_ = width; height_ = height; refresh_hz_ = refreshHz;
    bitrate_kbps_ = allocation.total_kbps; dual_ = dual444;
    // An initialization rejection may be stricter than a later rate change.
    // Try to improve the accepted target while keeping the working sessions.
    if (AllocateNvencBitrate(bitrateKbps, dual444).total_kbps > bitrate_kbps_)
        SetBitrateKbps(bitrateKbps);
    return true;
}

void DualNvEncEngine::Shutdown() {
    chroma_.reset(); base_.reset();
    width_ = height_ = refresh_hz_ = 0; bitrate_kbps_ = 0; frame_index_ = 0; dual_ = false;
}

bool DualNvEncEngine::SetBitrateKbps(uint32_t bitrateKbps) {
    if (!base_ || bitrateKbps < 1) { last_error_ = "NVENC bitrate change requires an initialized session and nonzero rate."; return false; }
    auto allocation = AllocateNvencBitrate(bitrateKbps, dual_);
    if (allocation.total_kbps == bitrate_kbps_) { last_error_.clear(); return true; }
    const uint32_t oldBase = base_->BitrateBps();
    unsigned retries = 0;
    for (;;) {
        bool changed = base_->ReconfigureBitrate(allocation.base_bps, last_error_);
        bool rejected = !changed && base_->RateRejected();
        if (changed && dual_) {
            changed = chroma_->ReconfigureBitrate(allocation.chroma_bps, last_error_);
            rejected = !changed && chroma_->RateRejected();
            if (!changed) {
                const auto chromaError = last_error_;
                std::string rollbackError;
                if (!base_->ReconfigureBitrate(oldBase, rollbackError)) {
                    // Report the actual configured targets even if rollback itself fails.
                    bitrate_kbps_ = static_cast<uint32_t>((static_cast<uint64_t>(base_->BitrateBps()) +
                                                          chroma_->BitrateBps()) / 1000u);
                    last_error_ = "Chroma reconfiguration failed: " + chromaError + "; base rollback failed: " + rollbackError;
                    return false;
                }
                last_error_ = "Chroma reconfiguration failed: " + chromaError + "; base bitrate restored.";
            }
        }
        if (changed) {
            bitrate_kbps_ = allocation.total_kbps;
            last_error_.clear();
            return true;
        }
        // Search toward the current working target after a driver rejection.
        // Each failed dual-stream attempt has already been rolled back.
        if (!rejected || allocation.total_kbps <= bitrate_kbps_ || ++retries > 8) return false;
        const uint32_t next = bitrate_kbps_ + (allocation.total_kbps - bitrate_kbps_) / 2u;
        if (next <= bitrate_kbps_) return false;
        allocation = AllocateNvencBitrate(next, dual_);
    }
}

bool DualNvEncEngine::EncodeFrame(ID3D11Texture2D* baseTexture, ID3D11Texture2D* chromaP010,
                                 bool forceIdr, DualEncodedResult& result) {
    const auto clearResult = [&result] {
        result.base_bitstream.clear();
        result.chroma_bitstream.clear();
        result.is_keyframe = false;
        result.encode_us = 0;
    };
    clearResult();
    if (!base_) { last_error_ = "NVENC encoder has not been initialized."; return false; }
    const auto start = Clock::now();
    bool baseKey = false, chromaKey = false;
    const uint64_t frameIndex = frame_index_++;
    // The stacked Cb/Cr input is twice as tall. Start it first so both
    // sessions can overlap, while still collecting and transmitting Y first.
    if (dual_ && (!chromaP010 || !chroma_)) {
        last_error_ = "Chroma NVENC session or input is unavailable.";
        return false;
    }
    if (dual_ && !chroma_->Submit(chromaP010, forceIdr, frameIndex, last_error_)) return false;
    if (!base_->Submit(baseTexture, forceIdr, frameIndex, last_error_)) {
        if (dual_) {
            std::vector<uint8_t> discarded;
            bool discardedKey = false;
            std::string drainError;
            if (!chroma_->Complete(discarded, discardedKey, drainError))
                last_error_ += " Chroma submission cleanup also failed: " + drainError;
        }
        return false;
    }
    std::string baseError, chromaError;
    const bool baseOk = base_->Complete(result.base_bitstream, baseKey, baseError);
    bool chromaOk = true;
    if (dual_) chromaOk = chroma_->Complete(result.chroma_bitstream, chromaKey, chromaError);
    if (!baseOk || !chromaOk) {
        last_error_ = !baseOk ? baseError : chromaError;
        if (!baseOk && !chromaOk) last_error_ += " Chroma completion also failed: " + chromaError;
        clearResult();
        return false;
    }
    result.is_keyframe = baseKey && (!dual_ || chromaKey);
    result.encode_us = static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count());
    return true;
}

} // namespace tetherxdr

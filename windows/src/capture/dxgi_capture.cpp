#include "capture/dxgi_capture.h"
#include "core/clock.h"
#include "core/logger.h"

#include <d3dcompiler.h>
#include <d3d11_4.h>
#include <d3d11_3.h>
#include <cstring>
#include <vector>

namespace tetherxdr {

using Microsoft::WRL::ComPtr;

struct ConvertParamsCB {
    uint32_t outW;
    uint32_t outH;
    uint32_t colorSpace;   // 0=sRGB/709, 1=DisplayP3, 2=BT2020 PQ HDR10
    uint32_t isScRgbFp16;  // 1 if source is DXGI_FORMAT_R16G16B16A16_FLOAT
    uint32_t dual444;      // 1 if writing full-res Cb/Cr into chromaYOut
    uint32_t rotation;     // DXGI_MODE_ROTATION
    uint32_t pad[2];
};

// Embedded HLSL Compute Shaders: zero-copy GPU conversion RGB/scRGB -> 10-bit P010 (Single 4:2:0 or Dual-Stream HW 4:4:4)
static const char* kConvertHlsl = R"(
cbuffer ConvertParams : register(b0) {
    uint outW;
    uint outH;
    uint colorSpace;
    uint isScRgbFp16;
    uint dual444;
    uint outputRotation;
    uint2 pad;
};

Texture2D<float4> srcTex : register(t0);
SamplerState linSampler : register(s0);

RWTexture2D<unorm float>  baseYOut    : register(u0);
RWTexture2D<unorm float>  chromaYOut  : register(u1); // W x (2*H): top=Cb, bottom=Cr
RWTexture2D<unorm float2> baseUVOut   : register(u2);

float3 LinearToSrgb(float3 c) {
    c = saturate(c);
    float3 low = c * 12.92;
    float3 high = 1.055 * pow(max(c, 1e-6), 1.0 / 2.4) - 0.055;
    return (c <= 0.0031308) ? low : high;
}

// Linear Rec.709 (scRGB 1.0 = 80 nits) -> Linear BT.2020 -> ST.2084 PQ
float3 ScRgbToBt2020Pq(float3 scRgb) {
    float3 nits709 = max(scRgb, 0.0) * 80.0;
    float3 nits2020;
    nits2020.r = 0.6274040 * nits709.r + 0.3292820 * nits709.g + 0.0433136 * nits709.b;
    nits2020.g = 0.0690970 * nits709.r + 0.9195400 * nits709.g + 0.0113612 * nits709.b;
    nits2020.b = 0.0163916 * nits709.r + 0.0880132 * nits709.g + 0.8955950 * nits709.b;

    float3 L = saturate(nits2020 / 10000.0);
    const float m1 = 0.1593017578125;
    const float m2 = 78.84375;
    const float c1 = 0.8359375;
    const float c2 = 18.8515625;
    const float c3 = 18.6875;
    float3 Lm1 = pow(max(L, 0.0), m1);
    return saturate(pow((c1 + c2 * Lm1) / (1.0 + c3 * Lm1), m2));
}

float3 SampleEncodedRgb(float2 uv) {
    // Desktop Duplication surfaces remain in their unrotated orientation.
    // Map oriented output pixels back to the acquired texture coordinate.
    if (outputRotation == 2) uv = float2(uv.y, 1.0 - uv.x);
    else if (outputRotation == 3) uv = 1.0 - uv;
    else if (outputRotation == 4) uv = float2(1.0 - uv.y, uv.x);
    float3 rgb = srcTex.SampleLevel(linSampler, uv, 0).rgb;
    if (isScRgbFp16 != 0) {
        if (colorSpace == 2) {
            return ScRgbToBt2020Pq(rgb);
        } else {
            return LinearToSrgb(rgb);
        }
    }
    return saturate(rgb);
}

float3 RgbToYCbCr(float3 rgb) {
    float y, cb, cr;
    if (colorSpace == 2) {
        // BT.2020 NCL
        y  =  0.26270 * rgb.r + 0.67800 * rgb.g + 0.05930 * rgb.b;
        cb = (rgb.b - y) / 1.88140;
        cr = (rgb.r - y) / 1.47460;
    } else {
        // BT.709 / Display P3 NCL
        y  =  0.21260 * rgb.r + 0.71520 * rgb.g + 0.07220 * rgb.b;
        cb = (rgb.b - y) / 1.85560;
        cr = (rgb.r - y) / 1.57480;
    }
    // Video/limited range (16..235 / 16..240 scaled to [0..1]) for broad VideoToolbox HW compatibility
    float yOut  = (16.0 + 219.0 * y) / 255.0;
    float cbOut = (128.0 + 224.0 * cb) / 255.0;
    float crOut = (128.0 + 224.0 * cr) / 255.0;
    return saturate(float3(yOut, cbOut, crOut));
}

[numthreads(16, 16, 1)]
void CS_LumaAndDual444(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= outW || tid.y >= outH) return;
    float2 uv = (float2(tid.xy) + 0.5) / float2(outW, outH);
    float3 ycc = RgbToYCbCr(CompositeCursor(SampleEncodedRgb(uv), tid.xy));

    baseYOut[tid.xy] = ycc.x;
    // Match CS_ChromaUV's sample point exactly: its UV is the odd pixel
    // coordinate divided by the full dimensions (without the luma +0.5).
    // Folding this write into the luma dispatch avoids a second dispatch.
    if ((tid.x & 1) != 0 && (tid.y & 1) != 0) {
        float2 chromaUv = float2(tid.xy) / float2(outW, outH);
        float3 chromaYcc = RgbToYCbCr(CompositeCursor(SampleEncodedRgb(chromaUv), tid.xy));
        baseUVOut[uint2(tid.x / 2, tid.y / 2)] = chromaYcc.yz;
    }
    if (dual444 != 0) {
        chromaYOut[uint2(tid.x, tid.y)] = ycc.y;
        chromaYOut[uint2(tid.x, tid.y + outH)] = ycc.z;
    }
}
)";

DxgiCapture::~DxgiCapture() {
    Shutdown();
}

void DxgiCapture::Shutdown() {
    duplication_.Reset();
    cursor_.Reset();
    acquired_srv_.Reset();
    acquired_copy_.Reset();
    base_y_uav_.Reset();
    base_uv_uav_.Reset();
    base_p010_.Reset();
    nv12_uv_uav_.Reset();
    nv12_y_uav_.Reset();
    base_nv12_.Reset();
    chroma_y_uav_.Reset();
    chroma_uv_uav_.Reset();
    chroma_p010_.Reset();
    cs_p010_luma_dual_.Reset();
    cb_params_.Reset();
    linear_sampler_.Reset();
    context_.Reset();
    device_.Reset();
}

bool DxgiCapture::Initialize(const std::wstring& targetDisplayDevice,
                             uint16_t outWidth,
                             uint16_t outHeight,
                             bool enableDual444,
                             ColorSpace colorSpace,
                             bool sdrH264) {
    Shutdown();
    out_width_ = outWidth;
    out_height_ = outHeight;
    dual_444_ = enableDual444;
    sdr_h264_ = sdrH264;
    color_space_ = sdrH264 ? ColorSpace::SrgbRec709 : colorSpace;

    if (sdr_h264_ && dual_444_) {
        TXDR_LOG_ERR("SDR H.264 capture is single-stream NV12 and cannot enable dual 4:4:4.");
        return false;
    }

    // P010 is 4:2:0; odd or zero dimensions cannot describe valid plane layouts.
    // Also keep the stacked chroma texture within D3D11's 2D texture limits.
    if (out_width_ == 0 || out_height_ == 0 || (out_width_ & 1) || (out_height_ & 1) ||
        (dual_444_ && static_cast<uint32_t>(out_height_) * 2 > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION)) {
        TXDR_LOG_ERR("Invalid output dimensions for P010 capture: " + std::to_string(out_width_) + "x" + std::to_string(out_height_));
        return false;
    }

    ComPtr<IDXGIFactory6> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        TXDR_LOG_ERR("CreateDXGIFactory1 failed.");
        return false;
    }

    ComPtr<IDXGIAdapter1> matchedAdapter;
    ComPtr<IDXGIOutput> matchedOutput;

    for (UINT ai = 0; ; ++ai) {
        ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(ai, &adapter) == DXGI_ERROR_NOT_FOUND) break;

        DXGI_ADAPTER_DESC1 aDesc{};
        adapter->GetDesc1(&aDesc);
        if (aDesc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;

        for (UINT oi = 0; ; ++oi) {
            ComPtr<IDXGIOutput> output;
            if (adapter->EnumOutputs(oi, &output) == DXGI_ERROR_NOT_FOUND) break;

            DXGI_OUTPUT_DESC oDesc{};
            output->GetDesc(&oDesc);
            if (!targetDisplayDevice.empty() && targetDisplayDevice == oDesc.DeviceName) {
                matchedAdapter = adapter;
                matchedOutput = output;
                break;
            }
            if (targetDisplayDevice.empty() && !matchedOutput) {
                matchedAdapter = adapter;
                matchedOutput = output;
            }
        }
        if (matchedOutput && !targetDisplayDevice.empty()) {
            DXGI_OUTPUT_DESC oDesc{};
            matchedOutput->GetDesc(&oDesc);
            if (targetDisplayDevice == oDesc.DeviceName) break;
        }
    }

    if (!matchedAdapter || !matchedOutput) {
        TXDR_LOG_ERR("No DXGI output found for capture.");
        return false;
    }

    DXGI_ADAPTER_DESC1 chosenDesc{};
    matchedAdapter->GetDesc1(&chosenDesc);
    char gpuNameUtf8[256]{};
    WideCharToMultiByte(CP_UTF8, 0, chosenDesc.Description, -1, gpuNameUtf8, sizeof(gpuNameUtf8), nullptr, nullptr);
    TXDR_LOG_INFO(std::string("DXGI Capture bound to GPU: ") + gpuNameUtf8);

    D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    UINT createFlags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    HRESULT hr = D3D11CreateDevice(
        matchedAdapter.Get(),
        D3D_DRIVER_TYPE_UNKNOWN,
        nullptr,
        createFlags,
        levels,
        ARRAYSIZE(levels),
        D3D11_SDK_VERSION,
        &device_,
        nullptr,
        &context_);

    // D3D11 runtimes predating 11.1 reject a feature-level list containing 11.1.
    if (hr == E_INVALIDARG) {
        const D3D_FEATURE_LEVEL fallbackLevels[] = { D3D_FEATURE_LEVEL_11_0 };
        hr = D3D11CreateDevice(matchedAdapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
            createFlags, fallbackLevels, ARRAYSIZE(fallbackLevels), D3D11_SDK_VERSION,
            &device_, nullptr, &context_);
    }

    if (FAILED(hr)) {
        TXDR_LOG_ERR("D3D11CreateDevice failed with hr=" + std::to_string(hr));
        return false;
    }

    if (!cursor_.Initialize(device_.Get())) {
        TXDR_LOG_ERR("D3D11 cursor overlay constant buffer initialization failed.");
        return false;
    }

    ComPtr<ID3D11Multithread> mt;
    if (SUCCEEDED(context_.As(&mt))) {
        mt->SetMultithreadProtected(TRUE);
    }

    // Prefer IDXGIOutput5::DuplicateOutput1 for native HDR FP16 & 10-bit SDR zero-copy capture
    ComPtr<IDXGIOutput5> output5;
    hr = E_NOINTERFACE;
    if (SUCCEEDED(matchedOutput.As(&output5))) {
        const DXGI_FORMAT formats[] = {
            DXGI_FORMAT_R16G16B16A16_FLOAT,
            DXGI_FORMAT_R10G10B10A2_UNORM,
            DXGI_FORMAT_B8G8R8A8_UNORM
        };
        hr = output5->DuplicateOutput1(device_.Get(), 0, ARRAYSIZE(formats), formats, &duplication_);
    }
    if (FAILED(hr) || !duplication_) {
        ComPtr<IDXGIOutput1> output1;
        if (SUCCEEDED(matchedOutput.As(&output1))) {
            hr = output1->DuplicateOutput(device_.Get(), &duplication_);
        }
    }

    if (FAILED(hr) || !duplication_) {
        TXDR_LOG_ERR("DXGI DuplicateOutput1 failed with hr=" + std::to_string(hr));
        return false;
    }
    DXGI_OUTDUPL_DESC duplicationDesc{};
    duplication_->GetDesc(&duplicationDesc);
    output_rotation_ = duplicationDesc.Rotation == DXGI_MODE_ROTATION_UNSPECIFIED
        ? DXGI_MODE_ROTATION_IDENTITY : duplicationDesc.Rotation;

    if (!CreateComputeShaders() || !CreateOutputTextures()) {
        return false;
    }

    return true;
}

bool DxgiCapture::CreateComputeShaders() {
    auto compileCs = [&](const char* entry, ComPtr<ID3D11ComputeShader>& outCs) -> bool {
        ComPtr<ID3DBlob> blob, err;
        const std::string shaderSource = std::string(CursorCompositor::ShaderSource()) + kConvertHlsl;
        HRESULT hr = D3DCompile(
            shaderSource.data(), shaderSource.size(), "tetherxdr_convert.hlsl",
            nullptr, nullptr, entry, "cs_5_0",
            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &err);
        if (FAILED(hr)) {
            std::string e = err ? std::string(static_cast<const char*>(err->GetBufferPointer()), err->GetBufferSize()) : "unknown";
            TXDR_LOG_ERR(std::string("HLSL compile failed (") + entry + "): " + e);
            return false;
        }
        hr = device_->CreateComputeShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &outCs);
        return SUCCEEDED(hr);
    };

    if (!compileCs("CS_LumaAndDual444", cs_p010_luma_dual_)) return false;

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = sizeof(ConvertParamsCB);
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device_->CreateBuffer(&cbd, nullptr, &cb_params_))) return false;

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    if (FAILED(device_->CreateSamplerState(&sd, &linear_sampler_))) return false;

    return true;
}

bool DxgiCapture::CreateOutputTextures() {
    if (sdr_h264_) {
        // D3D11.3 plane UAVs expose NV12 luma/chroma as R8/R8G8 UNORM. This is
        // intentionally a separate resource path; P010's existing views stay intact.
        ComPtr<ID3D11Device3> device3;
        if (FAILED(device_.As(&device3))) {
            TXDR_LOG_ERR("SDR H.264 NV12 capture requires ID3D11Device3 plane UAV support.");
            return false;
        }
        D3D11_TEXTURE2D_DESC td{};
        td.Width = out_width_; td.Height = out_height_; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_NV12; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
        HRESULT hr = device_->CreateTexture2D(&td, nullptr, &base_nv12_);
        if (FAILED(hr)) {
            TXDR_LOG_ERR("CreateTexture2D(DXGI_FORMAT_NV12) with UAV binding failed (hr=" + std::to_string(hr) + ").");
            return false;
        }
        D3D11_UNORDERED_ACCESS_VIEW_DESC1 yd{};
        yd.Format = DXGI_FORMAT_R8_UNORM;
        yd.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
        yd.Texture2D.PlaneSlice = 0;
        ComPtr<ID3D11UnorderedAccessView1> yView1;
        hr = device3->CreateUnorderedAccessView1(base_nv12_.Get(), &yd, &yView1);
        if (FAILED(hr)) {
            TXDR_LOG_ERR("NV12 luma R8_UNORM plane UAV is unsupported (hr=" + std::to_string(hr) + ").");
            return false;
        }
        if (FAILED(yView1.As(&nv12_y_uav_))) {
            TXDR_LOG_ERR("Converting NV12 luma plane UAV to the D3D11 base interface failed.");
            return false;
        }
        D3D11_UNORDERED_ACCESS_VIEW_DESC1 uvd{};
        uvd.Format = DXGI_FORMAT_R8G8_UNORM;
        uvd.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
        uvd.Texture2D.PlaneSlice = 1;
        ComPtr<ID3D11UnorderedAccessView1> uvView1;
        hr = device3->CreateUnorderedAccessView1(base_nv12_.Get(), &uvd, &uvView1);
        if (FAILED(hr)) {
            TXDR_LOG_ERR("NV12 chroma R8G8_UNORM plane UAV is unsupported (hr=" + std::to_string(hr) + ").");
            return false;
        }
        if (FAILED(uvView1.As(&nv12_uv_uav_))) {
            TXDR_LOG_ERR("Converting NV12 chroma plane UAV to the D3D11 base interface failed.");
            return false;
        }
        return true;
    }

    auto createP010 = [&](uint32_t w, uint32_t h,
                          ComPtr<ID3D11Texture2D>& tex,
                          ComPtr<ID3D11UnorderedAccessView>& yUav,
                          ComPtr<ID3D11UnorderedAccessView>& uvUav) -> bool {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_P010;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;

        if (FAILED(device_->CreateTexture2D(&td, nullptr, &tex))) {
            TXDR_LOG_ERR("CreateTexture2D(DXGI_FORMAT_P010) failed for " + std::to_string(w) + "x" + std::to_string(h));
            return false;
        }

        D3D11_UNORDERED_ACCESS_VIEW_DESC yDesc{};
        yDesc.Format = DXGI_FORMAT_R16_UNORM;
        yDesc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
        HRESULT viewHr = device_->CreateUnorderedAccessView(tex.Get(), &yDesc, &yUav);
        if (FAILED(viewHr)) {
            TXDR_LOG_ERR("P010 luma UAV view is unsupported by this D3D11 driver (hr=" + std::to_string(viewHr) + "). Capture requires writable P010 plane views.");
            return false;
        }

        D3D11_UNORDERED_ACCESS_VIEW_DESC uvDesc{};
        uvDesc.Format = DXGI_FORMAT_R16G16_UNORM;
        uvDesc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
        viewHr = device_->CreateUnorderedAccessView(tex.Get(), &uvDesc, &uvUav);
        if (FAILED(viewHr)) {
            TXDR_LOG_ERR("P010 UV UAV view is unsupported by this D3D11 driver (hr=" + std::to_string(viewHr) + "). Capture requires writable P010 plane views.");
            return false;
        }

        return true;
    };

    if (!createP010(out_width_, out_height_, base_p010_, base_y_uav_, base_uv_uav_)) {
        return false;
    }
    if (dual_444_) {
        if (!createP010(out_width_, static_cast<uint32_t>(out_height_) * 2, chroma_p010_, chroma_y_uav_, chroma_uv_uav_)) {
            return false;
        }
        // The auxiliary HEVC stream carries Cb and Cr in its luma plane.
        // Its UV plane remains neutral for this texture's entire lifetime.
        // Center the clear inside the R16_UNORM bin for P010 neutral (512 << 6).
        constexpr float neutralUv = (32768.0f + 0.5f) / 65535.0f;
        const float neutral[4] = { neutralUv, neutralUv, 0.0f, 0.0f };
        context_->ClearUnorderedAccessViewFloat(chroma_uv_uav_.Get(), neutral);
    }
    return true;
}

int DxgiCapture::AcquireAndConvertFrame(uint32_t timeoutMs, CapturedGpuFrame& outFrame) {
    outFrame = {};
    if (!duplication_) return -1;

    uint64_t t0 = MonotonicClock::NowMicros();
    DXGI_OUTDUPL_FRAME_INFO frameInfo{};
    ComPtr<IDXGIResource> desktopRes;
    HRESULT hr = duplication_->AcquireNextFrame(timeoutMs, &frameInfo, &desktopRes);
    if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
        return 0;
    }
    if (hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_INVALID_CALL) {
        return -1;
    }
    if (FAILED(hr)) {
        return -1;
    }

    // DXGI reports pointer-only updates through AcquireNextFrame too. Position is
    // meaningful only when LastMouseUpdateTime is nonzero; shape bytes are sent
    // only when the system cursor shape changes.
    const bool previouslyVisible = cursor_.IsVisible() && cursor_.GetShapeView();
    const POINT previousPosition = cursor_.GetTopLeft();
    if (frameInfo.LastMouseUpdateTime.QuadPart != 0) {
        cursor_.UpdatePosition(frameInfo.PointerPosition);
    }
    if (frameInfo.PointerShapeBufferSize != 0) {
        constexpr UINT kMaxPointerShapeBytes = 64u * 1024u * 1024u;
        UINT bufferSize = frameInfo.PointerShapeBufferSize;
        if (bufferSize <= kMaxPointerShapeBytes) {
            std::vector<uint8_t> shapeBytes(bufferSize);
            UINT required = 0;
            DXGI_OUTDUPL_POINTER_SHAPE_INFO shapeInfo{};
            hr = duplication_->GetFramePointerShape(bufferSize, shapeBytes.data(), &required, &shapeInfo);
            if (hr == DXGI_ERROR_MORE_DATA && required > bufferSize && required <= kMaxPointerShapeBytes) {
                shapeBytes.resize(required);
                hr = duplication_->GetFramePointerShape(required, shapeBytes.data(), &required, &shapeInfo);
            }
            if (SUCCEEDED(hr) && required <= shapeBytes.size() &&
                cursor_.UpdateShape(device_.Get(), shapeInfo, shapeBytes.data(), required)) {
                // Shape cache updated; it is retained across position-only frames.
            } else {
                DXGI_OUTDUPL_POINTER_SHAPE_INFO invalid{};
                cursor_.UpdateShape(device_.Get(), invalid, nullptr, 0);
                TXDR_LOG_WARN("DXGI returned an unsupported or invalid cursor shape; cursor overlay disabled until the next shape update.");
            }
        } else {
            DXGI_OUTDUPL_POINTER_SHAPE_INFO invalid{};
            cursor_.UpdateShape(device_.Get(), invalid, nullptr, 0);
            TXDR_LOG_WARN("DXGI cursor shape exceeded the 64 MiB safety limit; cursor overlay disabled until the next shape update.");
        }
    }

    ComPtr<ID3D11Texture2D> srcTex;
    hr = desktopRes.As(&srcTex);
    if (FAILED(hr) || !srcTex) {
        duplication_->ReleaseFrame();
        TXDR_LOG_ERR("DXGI frame resource was not an ID3D11Texture2D (hr=" + std::to_string(hr) + ").");
        return -1;
    }

    D3D11_TEXTURE2D_DESC srcDesc{};
    srcTex->GetDesc(&srcDesc);
    const bool cached = acquired_srv_ && acquired_w_ == srcDesc.Width &&
        acquired_h_ == srcDesc.Height && acquired_format_ == srcDesc.Format;
    const bool pointerOnly = cached && frameInfo.LastPresentTime.QuadPart == 0 &&
        frameInfo.AccumulatedFrames == 0 && frameInfo.TotalMetadataBufferSize == 0;
    if (pointerOnly) {
        const bool visible = cursor_.IsVisible() && cursor_.GetShapeView();
        const POINT position = cursor_.GetTopLeft();
        const bool pointerChanged = visible != previouslyVisible ||
            (visible && (position.x != previousPosition.x || position.y != previousPosition.y ||
                         frameInfo.PointerShapeBufferSize != 0));
        if (!pointerChanged) {
            duplication_->ReleaseFrame();
            return 0;
        }
    }
    if (!cached) {
        acquired_copy_.Reset();
        acquired_srv_.Reset();
        D3D11_TEXTURE2D_DESC cpDesc = srcDesc;
        cpDesc.Usage = D3D11_USAGE_DEFAULT;
        cpDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        cpDesc.CPUAccessFlags = 0;
        cpDesc.MiscFlags = 0;
        if (FAILED(device_->CreateTexture2D(&cpDesc, nullptr, &acquired_copy_)) ||
            FAILED(device_->CreateShaderResourceView(acquired_copy_.Get(), nullptr, &acquired_srv_))) {
            duplication_->ReleaseFrame();
            return -1;
        }
        acquired_w_ = srcDesc.Width;
        acquired_h_ = srcDesc.Height;
        acquired_format_ = srcDesc.Format;
    }

    if (!pointerOnly) context_->CopyResource(acquired_copy_.Get(), srcTex.Get());
    duplication_->ReleaseFrame();
    uint64_t t1 = MonotonicClock::NowMicros();

    // Update constant buffer
    D3D11_MAPPED_SUBRESOURCE mapped{};
    hr = context_->Map(cb_params_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
    if (FAILED(hr)) {
        TXDR_LOG_ERR("Mapping DXGI conversion parameters failed (hr=" + std::to_string(hr) + ").");
        return -1;
    }
    auto* cb = reinterpret_cast<ConvertParamsCB*>(mapped.pData);
    cb->outW = out_width_;
    cb->outH = out_height_;
    cb->colorSpace = static_cast<uint32_t>(color_space_);
    cb->isScRgbFp16 = (acquired_format_ == DXGI_FORMAT_R16G16B16A16_FLOAT) ? 1u : 0u;
    cb->dual444 = dual_444_ ? 1u : 0u;
    cb->rotation = static_cast<uint32_t>(output_rotation_);
    context_->Unmap(cb_params_.Get(), 0);

    if (!cursor_.UpdateConstantBuffer(context_.Get(), out_width_, out_height_, srcDesc.Width, srcDesc.Height, output_rotation_)) {
        TXDR_LOG_ERR("Updating DXGI cursor overlay parameters failed.");
        return -1;
    }

    ID3D11ShaderResourceView* srvs[] = { acquired_srv_.Get(), cursor_.GetShapeView() };
    ID3D11SamplerState* samplers[] = { linear_sampler_.Get() };
    ID3D11Buffer* cbs[] = { cb_params_.Get(), cursor_.GetConstantBuffer() };
    context_->CSSetShaderResources(0, ARRAYSIZE(srvs), srvs);
    context_->CSSetSamplers(0, 1, samplers);
    context_->CSSetConstantBuffers(0, ARRAYSIZE(cbs), cbs);

    // Single pass: luma Y, 4:2:0 UV, and optional full-resolution Cb/Cr.
    ID3D11UnorderedAccessView* yUavs[] = {
        sdr_h264_ ? nv12_y_uav_.Get() : base_y_uav_.Get(),
        dual_444_ ? chroma_y_uav_.Get() : nullptr,
        sdr_h264_ ? nv12_uv_uav_.Get() : base_uv_uav_.Get()
    };
    context_->CSSetUnorderedAccessViews(0, ARRAYSIZE(yUavs), yUavs, nullptr);
    context_->CSSetShader(cs_p010_luma_dual_.Get(), nullptr, 0);
    context_->Dispatch((out_width_ + 15) / 16, (out_height_ + 15) / 16, 1);

    // Unbind UAVs so NVENC can read P010 textures cleanly
    ID3D11UnorderedAccessView* nullUavs[3] = { nullptr, nullptr, nullptr };
    ID3D11ShaderResourceView* nullSrvs[2] = { nullptr, nullptr };
    context_->CSSetUnorderedAccessViews(0, ARRAYSIZE(nullUavs), nullUavs, nullptr);
    context_->CSSetShaderResources(0, ARRAYSIZE(nullSrvs), nullSrvs);
    context_->Flush();

    uint64_t t2 = MonotonicClock::NowMicros();

    outFrame.base_nv12 = sdr_h264_ ? base_nv12_.Get() : nullptr;
    outFrame.base_p010 = sdr_h264_ ? nullptr : base_p010_.Get();
    outFrame.chroma_p010 = dual_444_ ? chroma_p010_.Get() : nullptr;
    outFrame.width = out_width_;
    outFrame.height = out_height_;
    outFrame.is_hdr_scrgb = !sdr_h264_ && (acquired_format_ == DXGI_FORMAT_R16G16B16A16_FLOAT);
    outFrame.capture_us = static_cast<uint32_t>(t1 - t0);
    outFrame.convert_us = static_cast<uint32_t>(t2 - t1);
    outFrame.capture_qpc_us = t0;
    return 1;
}

} // namespace tetherxdr

#include "capture/dxgi_capture.h"
#include "core/clock.h"
#include "core/logger.h"

#include <d3dcompiler.h>
#include <d3d11_4.h>
#include <d3d11_3.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <vector>

namespace tetherxdr {

using Microsoft::WRL::ComPtr;
namespace wgc = winrt::Windows::Graphics::Capture;
namespace directx = winrt::Windows::Graphics::DirectX;

class DxgiCapture::GraphicsCapture {
public:
    ~GraphicsCapture() {
        frame_ = nullptr;
        try {
            if (session_) session_.Close();
            if (pool_) pool_.Close();
        } catch (const winrt::hresult_error&) {}
        session_ = nullptr;
        pool_ = nullptr;
        if (mta_) CoDecrementMTAUsage(mta_);
    }

    bool Initialize(HMONITOR monitor, ID3D11Device* device, directx::DirectXPixelFormat format) {
        const char* operation = "initializing COM";
        try {
            winrt::check_hresult(CoIncrementMTAUsage(&mta_));
            if (!monitor || !wgc::GraphicsCaptureSession::IsSupported() || !signal_->event) return false;
            operation = "wrapping the D3D11 device";
            ComPtr<IDXGIDevice> dxgi;
            winrt::check_hresult(device->QueryInterface(IID_PPV_ARGS(&dxgi)));
            winrt::com_ptr<::IInspectable> wrapped;
            winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgi.Get(), wrapped.put()));
            operation = "creating the capture item";
            auto factory = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
            wgc::GraphicsCaptureItem item{nullptr};
            winrt::check_hresult(factory->CreateForMonitor(
                monitor, winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(item)));
            size_ = item.Size();
            operation = "creating the capture frame pool";
            pool_ = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(
                wrapped.as<directx::Direct3D11::IDirect3DDevice>(), format, kBuffers, size_);
            session_ = pool_.CreateCaptureSession(item);
            cursor_capture_setting_available_ = true;
            // Validate cursor isolation before advertising the overlay path. On
            // older Windows builds this property can be absent at runtime.
            cursor_capture_setting_known_ = false;
            if (!SetCursorCaptureEnabled(true)) {
                TXDR_LOG_WARN("WGC cursor exclusion is unavailable; using the captured cursor fallback.");
            }
            operation = "subscribing to capture events";
            pool_.FrameArrived([signal = signal_](auto&&, auto&&) { SetEvent(signal->event.get()); });
            item.Closed([signal = signal_](auto&&, auto&&) {
                signal->closed.store(true);
                SetEvent(signal->event.get());
            });
            operation = "starting the capture session";
            session_.StartCapture();
            return true;
        } catch (const winrt::hresult_error& error) {
            TXDR_LOG_WARN(std::string("Windows Graphics Capture failed while ") + operation +
                          ": " + std::to_string(error.code().value));
            return false;
        }
    }

    bool SetCursorCaptureEnabled(bool enabled) {
        if (!session_ || !cursor_capture_setting_available_) return false;
        if (cursor_capture_setting_known_ && cursor_capture_enabled_ == enabled) return true;
        try {
            session_.IsCursorCaptureEnabled(enabled);
            cursor_capture_enabled_ = enabled;
            cursor_capture_setting_known_ = true;
            return true;
        } catch (const winrt::hresult_error& error) {
            cursor_capture_setting_available_ = false;
            TXDR_LOG_WARN("WGC cursor capture setting is unsupported or failed: " +
                          std::to_string(error.code().value));
            return false;
        }
    }

    bool CanSetCursorCaptureEnabled() const { return cursor_capture_setting_available_; }

    int Acquire(uint32_t timeoutMs, ID3D11Texture2D** texture, uint32_t* sourceFrameAgeUs,
                bool* sourceFrameAgeValid) {
        try {
            if (sourceFrameAgeUs) *sourceFrameAgeUs = 0;
            if (sourceFrameAgeValid) *sourceFrameAgeValid = false;
            frame_ = nullptr;
            auto next = pool_.TryGetNextFrame();
            if (!next && WaitForSingleObject(signal_->event.get(), timeoutMs) == WAIT_OBJECT_0)
                next = pool_.TryGetNextFrame();
            if (signal_->closed.load()) return -1;
            if (!next) return 0;
            frame_ = next;
            for (int index = 1; index < kBuffers; ++index) {
                next = pool_.TryGetNextFrame();
                if (!next) break;
                frame_ = next;
            }
            if (sourceFrameAgeUs) {
                // SystemRelativeTime is the compositor's QPC timestamp, represented
                // as a WinRT TimeSpan in 100 ns ticks. MonotonicClock uses QPC too.
                const auto timestamp = frame_.SystemRelativeTime().count();
                if (timestamp > 0) {
                    const uint64_t frameQpcUs = static_cast<uint64_t>(timestamp) / 10;
                    const uint64_t nowUs = MonotonicClock::NowMicros();
                    if (frameQpcUs <= nowUs && nowUs - frameQpcUs <= UINT32_MAX) {
                        *sourceFrameAgeUs = static_cast<uint32_t>(nowUs - frameQpcUs);
                        if (sourceFrameAgeValid) *sourceFrameAgeValid = true;
                    }
                }
            }
            const auto content = frame_.ContentSize();
            if (content.Width != size_.Width || content.Height != size_.Height) return -1;
            const auto access = frame_.Surface().as<
                ::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
            winrt::check_hresult(access->GetInterface(IID_PPV_ARGS(texture)));
            return 1;
        } catch (const winrt::hresult_error& error) {
            TXDR_LOG_WARN("Windows Graphics Capture frame failed: " + std::to_string(error.code().value));
            return -1;
        }
    }

private:
    static constexpr int kBuffers = 2;
    struct FrameSignal {
        winrt::handle event{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
        std::atomic<bool> closed{false};
    };
    std::shared_ptr<FrameSignal> signal_ = std::make_shared<FrameSignal>();
    CO_MTA_USAGE_COOKIE mta_ = nullptr;
    winrt::Windows::Graphics::SizeInt32 size_{};
    wgc::Direct3D11CaptureFrame frame_{nullptr};
    wgc::Direct3D11CaptureFramePool pool_{nullptr};
    wgc::GraphicsCaptureSession session_{nullptr};
    bool cursor_capture_setting_available_ = false;
    bool cursor_capture_setting_known_ = false;
    bool cursor_capture_enabled_ = true;
};

namespace {
HMONITOR FindCaptureMonitor(const wchar_t* deviceName) {
    struct Match { const wchar_t* device; HMONITOR monitor = nullptr; } match{deviceName};
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR monitor, HDC, LPRECT, LPARAM context) -> BOOL {
        auto& match = *reinterpret_cast<Match*>(context);
        MONITORINFOEXW info{};
        info.cbSize = sizeof(info);
        if (GetMonitorInfoW(monitor, &info) && _wcsicmp(info.szDevice, match.device) == 0) {
            match.monitor = monitor;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&match));
    return match.monitor;
}

HRESULT CreateCaptureDevice(IDXGIAdapter* adapter, ID3D11Device** device, ID3D11DeviceContext** context) {
    constexpr D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    constexpr UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    HRESULT hr = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags, levels,
                                  ARRAYSIZE(levels), D3D11_SDK_VERSION, device, nullptr, context);
    if (hr == E_INVALIDARG) {
        hr = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags, &levels[1], 1,
                               D3D11_SDK_VERSION, device, nullptr, context);
    }
    return hr;
}

D3D11_BOX DesktopUpdateBox(IDXGIOutputDuplication* duplication, const DXGI_OUTDUPL_FRAME_INFO& frameInfo,
                           const D3D11_TEXTURE2D_DESC& surface, std::vector<RECT>& dirtyRects,
                           std::vector<DXGI_OUTDUPL_MOVE_RECT>& moveRects) {
    const D3D11_BOX full{0, 0, 0, surface.Width, surface.Height, 1};
    if (frameInfo.TotalMetadataBufferSize == 0) return full;

    const auto bytes = frameInfo.TotalMetadataBufferSize;
    dirtyRects.resize(bytes / sizeof(RECT));
    moveRects.resize(bytes / sizeof(DXGI_OUTDUPL_MOVE_RECT));
    UINT dirtyBytes = 0, moveBytes = 0;
    if (FAILED(duplication->GetFrameDirtyRects(
            static_cast<UINT>(dirtyRects.size() * sizeof(RECT)), dirtyRects.data(), &dirtyBytes)) ||
        FAILED(duplication->GetFrameMoveRects(
            static_cast<UINT>(moveRects.size() * sizeof(DXGI_OUTDUPL_MOVE_RECT)), moveRects.data(), &moveBytes))) {
        return full;
    }

    const RECT bounds{0, 0, static_cast<LONG>(surface.Width), static_cast<LONG>(surface.Height)};
    RECT updated{};
    const auto addRect = [&](const RECT& rect) {
        RECT clipped{};
        if (IntersectRect(&clipped, &rect, &bounds)) UnionRect(&updated, &updated, &clipped);
    };
    for (size_t i = 0; i < dirtyBytes / sizeof(RECT); ++i) addRect(dirtyRects[i]);
    // The current duplication texture already contains the moved pixels.
    for (size_t i = 0; i < moveBytes / sizeof(DXGI_OUTDUPL_MOVE_RECT); ++i) addRect(moveRects[i].DestinationRect);
    if (IsRectEmpty(&updated)) return full;
    return {static_cast<UINT>(updated.left), static_cast<UINT>(updated.top), 0,
            static_cast<UINT>(updated.right), static_cast<UINT>(updated.bottom), 1};
}
}

struct ConvertParamsCB {
    uint32_t outW;
    uint32_t outH;
    uint32_t colorSpace;   // 0=sRGB/709, 1=DisplayP3, 2=BT2020 PQ HDR10
    uint32_t isScRgbFp16;  // 1 if source is DXGI_FORMAT_R16G16B16A16_FLOAT
    uint32_t dual444;      // 1 if writing full-res Cb/Cr into chromaYOut
    uint32_t rotation;     // DXGI_MODE_ROTATION
    uint32_t enableNv12Dither;
    uint32_t highQualityChroma;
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
    uint enableNv12Dither;
    uint highQualityChroma;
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

// Stable 4x4 Bayer noise decorrelates SDR luma quantization from smooth gradients.
// Keep the excursion below half an 8-bit code value and leave legal black/white exact.
float DitherNv12Luma(uint2 pixel) {
    static const float bayer[16] = {
        0.0,  8.0,  2.0, 10.0,
        12.0, 4.0, 14.0,  6.0,
        3.0, 11.0,  1.0,  9.0,
        15.0, 7.0, 13.0,  5.0
    };
    const uint index = (pixel.y & 3) * 4 + (pixel.x & 3);
    return ((bayer[index] + 0.5) / 16.0 - 0.5) / 255.0;
}

[numthreads(16, 16, 1)]
void CS_LumaAndDual444(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= outW || tid.y >= outH) return;
    float2 uv = (float2(tid.xy) + 0.5) / float2(outW, outH);
    float3 ycc = RgbToYCbCr(CompositeCursor(SampleEncodedRgb(uv), tid.xy));

    if (enableNv12Dither != 0 && ycc.x > (16.0 / 255.0) && ycc.x < (235.0 / 255.0)) {
        ycc.x = clamp(ycc.x + DitherNv12Luma(tid.xy), 16.0 / 255.0, 235.0 / 255.0);
    }

    baseYOut[tid.xy] = ycc.x;
    // Match CS_ChromaUV's sample point exactly: its UV is the odd pixel
    // coordinate divided by the full dimensions (without the luma +0.5).
    // Folding this write into the luma dispatch avoids a second dispatch.
    if ((tid.x & 1) != 0 && (tid.y & 1) != 0) {
        float3 chromaYcc;
        if (highQualityChroma != 0) {
            uint2 firstPixel = tid.xy - 1;
            float3 sum = 0.0;
            [unroll] for (uint dy = 0; dy < 2; ++dy) {
                [unroll] for (uint dx = 0; dx < 2; ++dx) {
                    uint2 pixel = firstPixel + uint2(dx, dy);
                    float2 sampleUv = (float2(pixel) + 0.5) / float2(outW, outH);
                    sum += RgbToYCbCr(CompositeCursor(SampleEncodedRgb(sampleUv), pixel));
                }
            }
            chromaYcc = sum * 0.25;
        } else {
            // Preserve legacy point-sampled chroma exactly for profiles 0 and 1.
            float2 chromaUv = float2(tid.xy) / float2(outW, outH);
            chromaYcc = RgbToYCbCr(CompositeCursor(SampleEncodedRgb(chromaUv), tid.xy));
        }
        baseUVOut[uint2(tid.x / 2, tid.y / 2)] = chromaYcc.yz;
    }
    if (dual444 != 0) {
        chromaYOut[uint2(tid.x, tid.y)] = ycc.y;
        chromaYOut[uint2(tid.x, tid.y + outH)] = ycc.z;
    }
}
)";

DxgiCapture::DxgiCapture() = default;

DxgiCapture::~DxgiCapture() {
    Shutdown();
}

void DxgiCapture::Shutdown() {
    graphics_capture_.reset();
    duplication_.Reset();
    cursor_.Reset();
    cursor_.SetEnabled(true);
    remote_mouse_activity_.Clear();
    host_cursor_overlay_requested_.store(false, std::memory_order_release);
    host_cursor_isolated_.store(false, std::memory_order_release);
    cursor_hiding_supported_.store(false, std::memory_order_release);
    wgc_backend_.store(false, std::memory_order_release);
    cursor_hide_requested_ = false;
    cursor_actually_hidden_ = false;
    acquired_srv_.Reset();
    acquired_copy_.Reset();
    cross_adapter_readback_.Reset();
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
    capture_context_.Reset();
    context_.Reset();
    device_.Reset();
}

void DxgiCapture::NotifyRemoteMouseActivity() {
    remote_mouse_activity_.Notify(MonotonicClock::NowMicros());
}

void DxgiCapture::ClearRemoteMouseActivity() {
    remote_mouse_activity_.Clear();
}

void DxgiCapture::SetHostCursorOverlayActive(bool active) {
    host_cursor_overlay_requested_.store(active, std::memory_order_release);
}

bool DxgiCapture::Initialize(const std::wstring& targetDisplayDevice,
                             uint16_t outWidth,
                             uint16_t outHeight,
                             bool enableDual444,
                             ColorSpace colorSpace,
                             bool sdrH264,
                             bool highQualityChroma) {
    Shutdown();
    out_width_ = outWidth;
    out_height_ = outHeight;
    dual_444_ = enableDual444;
    sdr_h264_ = sdrH264;
    high_quality_chroma_ = highQualityChroma && sdrH264;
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
    ComPtr<IDXGIAdapter1> nvidiaAdapter;
    ComPtr<IDXGIOutput> matchedOutput;

    for (UINT ai = 0; ; ++ai) {
        ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(ai, &adapter) == DXGI_ERROR_NOT_FOUND) break;

        DXGI_ADAPTER_DESC1 aDesc{};
        adapter->GetDesc1(&aDesc);
        if (aDesc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
        if (!nvidiaAdapter && aDesc.VendorId == 0x10de) nvidiaAdapter = adapter;
        if (matchedOutput && !targetDisplayDevice.empty()) continue;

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

    ComPtr<ID3D11Device> captureDevice;
    HRESULT hr = CreateCaptureDevice(matchedAdapter.Get(), &captureDevice, &capture_context_);
    if (FAILED(hr)) {
        TXDR_LOG_ERR("Creating the DXGI capture device failed: " + std::to_string(hr));
        return false;
    }
    if (chosenDesc.VendorId != 0x10de && nvidiaAdapter) {
        hr = CreateCaptureDevice(nvidiaAdapter.Get(), &device_, &context_);
        if (FAILED(hr)) {
            TXDR_LOG_ERR("Creating the NVENC adapter device failed: " + std::to_string(hr));
            return false;
        }
        TXDR_LOG_INFO("Using cross-adapter desktop capture and NVIDIA encoding.");
    } else {
        device_ = captureDevice;
        context_ = capture_context_;
    }

    if (!cursor_.Initialize(device_.Get())) {
        TXDR_LOG_ERR("D3D11 cursor overlay constant buffer initialization failed.");
        return false;
    }

    ComPtr<ID3D11Multithread> mt;
    if (SUCCEEDED(context_.As(&mt))) {
        mt->SetMultithreadProtected(TRUE);
    }

    if (capture_context_.Get() != context_.Get()) {
        ComPtr<IDXGIOutput6> advancedOutput;
        DXGI_OUTPUT_DESC1 advancedDesc{};
        const bool highBitDepth = SUCCEEDED(matchedOutput.As(&advancedOutput)) &&
            SUCCEEDED(advancedOutput->GetDesc1(&advancedDesc)) && advancedDesc.BitsPerColor > 8;
        const auto format = color_space_ == ColorSpace::Bt2020PqHdr10 || highBitDepth
            ? directx::DirectXPixelFormat::R16G16B16A16Float
            : directx::DirectXPixelFormat::B8G8R8A8UIntNormalized;
        DXGI_OUTPUT_DESC output{};
        if (SUCCEEDED(matchedOutput->GetDesc(&output))) {
            for (int attempt = 0; attempt < 4; ++attempt) {
                // Indirect outputs are exposed by DXGI before the desktop capture
                // broker accepts their monitor handles after a topology change.
                if (attempt != 0) Sleep(160);
                const auto monitor = FindCaptureMonitor(output.DeviceName);
                if (!monitor) continue;
                auto source = std::make_unique<GraphicsCapture>();
                if (!source->Initialize(monitor, device_.Get(), format)) continue;
                graphics_capture_ = std::move(source);
                wgc_backend_.store(true, std::memory_order_release);
                cursor_hiding_supported_.store(graphics_capture_->CanSetCursorCaptureEnabled(), std::memory_order_release);
                output_rotation_ = DXGI_MODE_ROTATION_IDENTITY;
                TXDR_LOG_INFO("Windows Graphics Capture delivers cross-adapter frames directly to the encoding GPU.");
                return CreateComputeShaders() && CreateOutputTextures();
            }
        }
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
        hr = output5->DuplicateOutput1(captureDevice.Get(), 0, ARRAYSIZE(formats), formats, &duplication_);
    }
    if (FAILED(hr) || !duplication_) {
        ComPtr<IDXGIOutput1> output1;
        if (SUCCEEDED(matchedOutput.As(&output1))) {
            hr = output1->DuplicateOutput(captureDevice.Get(), &duplication_);
        }
    }
    if (FAILED(hr) || !duplication_) {
        TXDR_LOG_ERR("DXGI DuplicateOutput1 failed with hr=" + std::to_string(hr));
        return false;
    }
    wgc_backend_.store(false, std::memory_order_release);
    // Desktop Duplication reports the pointer separately from desktop pixels,
    // but wait for pointer metadata before advertising isolation to the client.
    cursor_hiding_supported_.store(false, std::memory_order_release);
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

bool DxgiCapture::UpdateDuplicationPointer(const DXGI_OUTDUPL_FRAME_INFO& frameInfo) {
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
            HRESULT hr = duplication_->GetFramePointerShape(bufferSize, shapeBytes.data(), &required, &shapeInfo);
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

    const bool visible = cursor_.IsVisible() && cursor_.GetShapeView();
    const POINT position = cursor_.GetTopLeft();
    return visible != previouslyVisible ||
        (visible && (position.x != previousPosition.x || position.y != previousPosition.y ||
                     frameInfo.PointerShapeBufferSize != 0));
}

int DxgiCapture::AcquireAndConvertFrame(uint32_t timeoutMs, CapturedGpuFrame& outFrame) {
    outFrame = {};
    const uint64_t t0 = MonotonicClock::NowMicros();
    const bool hostOverlayRequested = host_cursor_overlay_requested_.load(std::memory_order_acquire);
    const bool hideCursor = remote_mouse_activity_.IsActive(t0) || hostOverlayRequested;
    if (hideCursor != cursor_hide_requested_) {
        bool applied = true;
        if (graphics_capture_) {
            applied = graphics_capture_->SetCursorCaptureEnabled(!hideCursor);
        } else {
            cursor_.SetEnabled(!hideCursor);
        }
        if (applied) cursor_actually_hidden_ = hideCursor;
        else cursor_hiding_supported_.store(false, std::memory_order_release);
        cursor_hide_requested_ = hideCursor;
        static const bool traceInput = GetEnvironmentVariableW(L"TETHERXDR_INPUT_TRACE", nullptr, 0) != 0;
        if (traceInput) {
            TXDR_LOG_INFO(std::string("[cursor-activity] backend=") + CaptureBackendName() +
                          " hide_requested=" + (hideCursor ? "true" : "false") +
                          " hardware_cursor_hidden=" + (cursor_actually_hidden_ ? "true" : "false") +
                          " setter=" + (applied ? "ok" : "unsupported-or-failed"));
        }
    }
    const bool isolated = hostOverlayRequested && !remote_mouse_activity_.IsActive(t0) && cursor_actually_hidden_ &&
        cursor_hiding_supported_.load(std::memory_order_acquire);
    host_cursor_isolated_.store(isolated, std::memory_order_release);
    DXGI_OUTDUPL_FRAME_INFO frameInfo{};
    ComPtr<ID3D11Texture2D> srcTex;
    HRESULT hr = S_OK;
    bool pointerChanged = false;
    uint32_t sourceFrameAgeUs = 0;
    bool sourceFrameAgeValid = false;
    if (graphics_capture_) {
        const int status = graphics_capture_->Acquire(timeoutMs, &srcTex, &sourceFrameAgeUs,
                                                      &sourceFrameAgeValid);
        if (status <= 0) return status;
    } else {
        if (!duplication_) return -1;
        ComPtr<IDXGIResource> desktopRes;
        hr = duplication_->AcquireNextFrame(timeoutMs, &frameInfo, &desktopRes);
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) return 0;
        if (FAILED(hr)) return -1;
        pointerChanged = UpdateDuplicationPointer(frameInfo);
        if (frameInfo.PointerPosition.Visible &&
            (frameInfo.LastMouseUpdateTime.QuadPart != 0 || frameInfo.PointerShapeBufferSize != 0)) {
            cursor_hiding_supported_.store(true, std::memory_order_release);
        }
        hr = desktopRes.As(&srcTex);
        if (FAILED(hr) || !srcTex) {
            duplication_->ReleaseFrame();
            TXDR_LOG_ERR("DXGI frame resource was not an ID3D11Texture2D (hr=" + std::to_string(hr) + ").");
            return -1;
        }
    }

    D3D11_TEXTURE2D_DESC srcDesc{};
    srcTex->GetDesc(&srcDesc);
    const bool cached = acquired_srv_ && acquired_w_ == srcDesc.Width &&
        acquired_h_ == srcDesc.Height && acquired_format_ == srcDesc.Format;
    const bool pointerOnly = duplication_ && cached && frameInfo.LastPresentTime.QuadPart == 0 &&
        frameInfo.AccumulatedFrames == 0 && frameInfo.TotalMetadataBufferSize == 0;
    if (pointerOnly && !pointerChanged) {
        duplication_->ReleaseFrame();
        return 0;
    }
    if (!cached) {
        acquired_copy_.Reset();
        acquired_srv_.Reset();
        cross_adapter_readback_.Reset();
        D3D11_TEXTURE2D_DESC cpDesc = srcDesc;
        cpDesc.Usage = D3D11_USAGE_DEFAULT;
        cpDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        cpDesc.CPUAccessFlags = 0;
        cpDesc.MiscFlags = 0;
        if (FAILED(device_->CreateTexture2D(&cpDesc, nullptr, &acquired_copy_)) ||
            FAILED(device_->CreateShaderResourceView(acquired_copy_.Get(), nullptr, &acquired_srv_))) {
            if (duplication_) duplication_->ReleaseFrame();
            return -1;
        }
        if (duplication_ && capture_context_.Get() != context_.Get()) {
            ComPtr<ID3D11Device> captureDevice;
            capture_context_->GetDevice(&captureDevice);
            cpDesc.Usage = D3D11_USAGE_STAGING;
            cpDesc.BindFlags = 0;
            cpDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(captureDevice->CreateTexture2D(&cpDesc, nullptr, &cross_adapter_readback_))) {
                duplication_->ReleaseFrame();
                TXDR_LOG_ERR("Creating the cross-adapter desktop staging texture failed.");
                return -1;
            }
        }
        acquired_w_ = srcDesc.Width;
        acquired_h_ = srcDesc.Height;
        acquired_format_ = srcDesc.Format;
        if (cross_adapter_readback_) {
            TXDR_LOG_INFO("Cross-adapter DXGI source format=" + std::to_string(static_cast<int>(srcDesc.Format)));
        }
    }

    if (!pointerOnly && cross_adapter_readback_) {
        const D3D11_BOX box = cached && output_rotation_ == DXGI_MODE_ROTATION_IDENTITY
            ? DesktopUpdateBox(duplication_.Get(), frameInfo, srcDesc, dirty_rects_, move_rects_)
            : D3D11_BOX{0, 0, 0, srcDesc.Width, srcDesc.Height, 1};
        capture_context_->CopySubresourceRegion(cross_adapter_readback_.Get(), 0, 0, 0, 0, srcTex.Get(), 0, &box);
        D3D11_MAPPED_SUBRESOURCE pixels{};
        hr = capture_context_->Map(cross_adapter_readback_.Get(), 0, D3D11_MAP_READ, 0, &pixels);
        if (FAILED(hr)) {
            duplication_->ReleaseFrame();
            TXDR_LOG_ERR("Reading the cross-adapter desktop staging texture failed: " + std::to_string(hr));
            return -1;
        }
        context_->UpdateSubresource(acquired_copy_.Get(), 0, &box, pixels.pData, pixels.RowPitch, 0);
        capture_context_->Unmap(cross_adapter_readback_.Get(), 0);
    } else if (!pointerOnly) {
        context_->CopyResource(acquired_copy_.Get(), srcTex.Get());
    }
    if (duplication_) duplication_->ReleaseFrame();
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
    cb->enableNv12Dither = sdr_h264_ ? 1u : 0u;
    cb->highQualityChroma = high_quality_chroma_ ? 1u : 0u;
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
    if (graphics_capture_ && sourceFrameAgeValid) {
        outFrame.source_frame_age_us = sourceFrameAgeUs;
        outFrame.source_frame_age_valid = true;
    }
    return 1;
}

} // namespace tetherxdr

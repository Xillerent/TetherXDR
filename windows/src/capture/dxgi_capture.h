#pragma once

#include <windows.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include "core/config.h"
#include "capture/remote_cursor_activity.h"
#include "capture/cursor_compositor.h"

namespace tetherxdr {

struct CapturedGpuFrame {
    ID3D11Texture2D* base_nv12 = nullptr;    // W x H NV12, for SDR H.264
    ID3D11Texture2D* base_p010 = nullptr;     // W x H P010 (10-bit Y + 4:2:0 UV)
    ID3D11Texture2D* chroma_p010 = nullptr;   // W x (2*H) P010 (stacked Cb + Cr in Y plane), null if 4:2:0 mode
    uint16_t width = 0;
    uint16_t height = 0;
    bool is_hdr_scrgb = false;
    uint32_t capture_us = 0;
    uint32_t convert_us = 0;
    uint64_t capture_qpc_us = 0;
    uint32_t source_frame_age_us = 0;
    bool source_frame_age_valid = false;
};

class DxgiCapture {
public:
    DxgiCapture();
    ~DxgiCapture();

    bool Initialize(const std::wstring& targetDisplayDevice,
                    uint16_t outWidth,
                    uint16_t outHeight,
                    bool enableDual444,
                    ColorSpace colorSpace,
                    bool sdrH264 = false,
                    bool highQualityChroma = false);
    void Shutdown();
    void NotifyRemoteMouseActivity();
    void ClearRemoteMouseActivity();
    void SetHostCursorOverlayActive(bool active);
    bool IsHostCursorOverlayIsolated() const { return host_cursor_isolated_.load(std::memory_order_acquire); }
    bool CanHideSystemCursor() const { return cursor_hiding_supported_.load(std::memory_order_acquire); }
    const char* CaptureBackendName() const { return wgc_backend_.load(std::memory_order_acquire) ? "WGC" : "DXGI"; }

    // Acquires the latest desktop frame and converts it to P010 or NV12 on the encoding GPU.
    // Returns: 1 = new frame ready, 0 = timeout (no screen change), -1 = access lost (need reinit)
    int AcquireAndConvertFrame(uint32_t timeoutMs, CapturedGpuFrame& outFrame);

    ID3D11Device* GetDevice() const { return device_.Get(); }
    ID3D11DeviceContext* GetContext() const { return context_.Get(); }
    uint16_t GetOutWidth() const { return out_width_; }
    uint16_t GetOutHeight() const { return out_height_; }
    bool IsDual444() const { return dual_444_; }

private:
    class GraphicsCapture;
    bool CreateComputeShaders();
    bool CreateOutputTextures();
    bool UpdateDuplicationPointer(const DXGI_OUTDUPL_FRAME_INFO& frameInfo);

    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> capture_context_;
    Microsoft::WRL::ComPtr<IDXGIOutputDuplication> duplication_;
    std::unique_ptr<GraphicsCapture> graphics_capture_;
    RemoteCursorActivity remote_mouse_activity_;
    std::atomic<bool> host_cursor_overlay_requested_{false};
    std::atomic<bool> host_cursor_isolated_{false};
    std::atomic<bool> cursor_hiding_supported_{false};
    std::atomic<bool> wgc_backend_{false};
    bool cursor_hide_requested_ = false; // capture thread only
    bool cursor_actually_hidden_ = false; // capture thread only

    Microsoft::WRL::ComPtr<ID3D11ComputeShader> cs_p010_luma_dual_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> cb_params_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> linear_sampler_;

    // Staging copy of last acquired desktop texture (for clean SRV binding & format consistency)
    Microsoft::WRL::ComPtr<ID3D11Texture2D> acquired_copy_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> acquired_srv_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> cross_adapter_readback_;
    std::vector<RECT> dirty_rects_;
    std::vector<DXGI_OUTDUPL_MOVE_RECT> move_rects_;
    DXGI_FORMAT acquired_format_ = DXGI_FORMAT_UNKNOWN;
    uint32_t acquired_w_ = 0;
    uint32_t acquired_h_ = 0;
    DXGI_MODE_ROTATION output_rotation_ = DXGI_MODE_ROTATION_IDENTITY;

    CursorCompositor cursor_;

    // Output NVENC-ready P010 textures + UAVs (R16_UNORM for Y plane, R16G16_UNORM for UV plane)
    Microsoft::WRL::ComPtr<ID3D11Texture2D> base_p010_;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> base_y_uav_;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> base_uv_uav_;

    // NV12 output is used only by the explicit SDR/H.264 mode.
    Microsoft::WRL::ComPtr<ID3D11Texture2D> base_nv12_;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> nv12_y_uav_;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> nv12_uv_uav_;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> chroma_p010_;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> chroma_y_uav_;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> chroma_uv_uav_;

    uint16_t out_width_ = 2420;
    uint16_t out_height_ = 1668;
    bool dual_444_ = false;
    bool sdr_h264_ = false;
    bool high_quality_chroma_ = false;
    ColorSpace color_space_ = ColorSpace::DisplayP3Sdr;
};

} // namespace tetherxdr

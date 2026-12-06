#pragma once

#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <cstdint>
#include <vector>

namespace tetherxdr {

struct CursorShaderParams {
    uint32_t enabled = 0;
    uint32_t type = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    int32_t left = 0;
    int32_t top = 0;
    uint32_t frame_width = 0;
    uint32_t frame_height = 0;
    uint32_t source_width = 0;
    uint32_t source_height = 0;
    uint32_t rotation = 1;
    uint32_t padding = 0;
};
static_assert(sizeof(CursorShaderParams) == 48);

// Maintains DXGI's separate pointer shape/position state and exposes a D3D11
// texture plus parameters consumed by the capture conversion compute shader.
class CursorCompositor {
public:
    bool Initialize(ID3D11Device* device);
    void Reset();
    void SetEnabled(bool enabled) { enabled_ = enabled; }
    bool IsEnabled() const { return enabled_; }
    bool UpdateShape(ID3D11Device* device, const DXGI_OUTDUPL_POINTER_SHAPE_INFO& info,
                     const void* bytes, size_t byteCount);
    void UpdatePosition(const DXGI_OUTDUPL_POINTER_POSITION& position);
    bool UpdateConstantBuffer(ID3D11DeviceContext* context,
                              uint32_t frameWidth, uint32_t frameHeight,
                              uint32_t sourceWidth, uint32_t sourceHeight,
                              DXGI_MODE_ROTATION rotation = DXGI_MODE_ROTATION_IDENTITY);

    ID3D11ShaderResourceView* GetShapeView() const { return shape_view_.Get(); }
    ID3D11Buffer* GetConstantBuffer() const { return params_buffer_.Get(); }
    const DXGI_OUTDUPL_POINTER_SHAPE_INFO& GetShapeInfo() const { return shape_info_; }
    bool IsVisible() const { return visible_; }
    POINT GetTopLeft() const { return top_left_; }

    static bool DecodeShape(const DXGI_OUTDUPL_POINTER_SHAPE_INFO& info,
                            const void* bytes, size_t byteCount,
                            std::vector<uint8_t>& rgba, uint32_t& width, uint32_t& height);
    static const char* ShaderSource();

private:
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> shape_view_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> params_buffer_;
    DXGI_OUTDUPL_POINTER_SHAPE_INFO shape_info_{};
    POINT top_left_{};
    bool visible_ = false;
    bool enabled_ = true;
};

} // namespace tetherxdr

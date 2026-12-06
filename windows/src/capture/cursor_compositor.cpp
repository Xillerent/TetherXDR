#include "capture/cursor_compositor.h"

#include <algorithm>
#include <cstring>
#include <limits>

namespace tetherxdr {
namespace {
constexpr uint32_t kMaxCursorDimension = 4096;
constexpr size_t kMaxCursorPixels = 16u * 1024u * 1024u;

bool ValidShapeExtent(uint32_t width, uint32_t height) {
    return width != 0 && height != 0 && width <= kMaxCursorDimension && height <= kMaxCursorDimension &&
           static_cast<uint64_t>(width) * height <= kMaxCursorPixels;
}

const char kCursorShader[] = R"(
cbuffer CursorParams : register(b1) {
    uint cursorEnabled;
    uint cursorType;
    uint cursorWidth;
    uint cursorHeight;
    int cursorLeft;
    int cursorTop;
    uint frameWidth;
    uint frameHeight;
    uint sourceWidth;
    uint sourceHeight;
    uint rotation;
    uint cursorPadding;
};
Texture2D<float4> cursorShapeTex : register(t1);

float3 CompositeCursor(float3 desktopRgb, uint2 framePixel) {
    if (cursorEnabled == 0 || frameWidth == 0 || frameHeight == 0 || sourceWidth == 0 || sourceHeight == 0) {
        return desktopRgb;
    }
    float2 uv = (float2(framePixel) + 0.5) / float2(frameWidth, frameHeight);
    if (rotation == 2) uv = float2(uv.y, 1.0 - uv.x);
    else if (rotation == 3) uv = 1.0 - uv;
    else if (rotation == 4) uv = float2(1.0 - uv.y, uv.x);
    float2 sourcePixelF = uv * float2(sourceWidth, sourceHeight);
    int2 local = int2(floor(sourcePixelF)) - int2(cursorLeft, cursorTop);
    if (local.x < 0 || local.y < 0 || local.x >= int(cursorWidth) || local.y >= int(cursorHeight)) return desktopRgb;

    float4 shape = cursorShapeTex.Load(int3(local, 0));
    if (cursorType == 2) { // DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR: straight-alpha ARGB DIB
        return lerp(desktopRgb, shape.rgb, shape.a);
    }
    if (cursorType == 4) { // MASKED_COLOR: alpha 0 replaces, alpha 255 XORs RGB
        if (shape.a < 0.5) return shape.rgb;
        uint3 screenBits = (uint3)round(saturate(desktopRgb) * 255.0);
        uint3 xorBits = (uint3)round(saturate(shape.rgb) * 255.0);
        return float3(screenBits ^ xorBits) / 255.0;
    }
    if (cursorType == 1) { // MONOCHROME: normalized R=AND, G=XOR masks
        bool andBit = shape.r >= 0.5;
        bool xorBit = shape.g >= 0.5;
        if (andBit) return xorBit ? (1.0 - desktopRgb) : desktopRgb;
        return xorBit ? float3(1.0, 1.0, 1.0) : float3(0.0, 0.0, 0.0);
    }
    return desktopRgb;
}
)";
} // namespace

bool CursorCompositor::Initialize(ID3D11Device* device) {
    Reset();
    if (!device) return false;
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = sizeof(CursorShaderParams);
    desc.Usage = D3D11_USAGE_DYNAMIC;
    desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    return SUCCEEDED(device->CreateBuffer(&desc, nullptr, &params_buffer_));
}

void CursorCompositor::Reset() {
    shape_view_.Reset();
    params_buffer_.Reset();
    shape_info_ = {};
    top_left_ = {};
    visible_ = false;
}

bool CursorCompositor::DecodeShape(const DXGI_OUTDUPL_POINTER_SHAPE_INFO& info,
                                   const void* bytes, size_t byteCount,
                                   std::vector<uint8_t>& rgba, uint32_t& width, uint32_t& height) {
    rgba.clear();
    width = 0;
    height = 0;
    if (!bytes || !info.Width || !info.Height || info.Width > kMaxCursorDimension ||
        info.Height > kMaxCursorDimension * 2u || info.Pitch == 0) return false;

    const bool monochrome = info.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME;
    if (monochrome && (info.Height & 1u)) return false;
    width = info.Width;
    height = monochrome ? info.Height / 2u : info.Height;
    if (!ValidShapeExtent(width, height)) return false;

    const size_t pitch = info.Pitch;
    const size_t sourceHeight = monochrome ? static_cast<size_t>(info.Height) : static_cast<size_t>(height);
    if (pitch > std::numeric_limits<size_t>::max() / sourceHeight || pitch * sourceHeight > byteCount) return false;
    const size_t pixelBytes = static_cast<size_t>(width) * height * 4u;
    if (pixelBytes > kMaxCursorPixels * 4u) return false;
    rgba.resize(pixelBytes);
    const auto* src = static_cast<const uint8_t*>(bytes);

    if (info.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR ||
        info.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR) {
        if (pitch < static_cast<size_t>(width) * 4u) { rgba.clear(); return false; }
        for (uint32_t y = 0; y < height; ++y) {
            for (uint32_t x = 0; x < width; ++x) {
                const uint8_t* bgra = src + static_cast<size_t>(y) * pitch + static_cast<size_t>(x) * 4u;
                uint8_t* out = rgba.data() + (static_cast<size_t>(y) * width + x) * 4u;
                out[0] = bgra[2]; out[1] = bgra[1]; out[2] = bgra[0]; out[3] = bgra[3];
            }
        }
        return true;
    }

    if (monochrome) {
        const size_t minimumPitch = (static_cast<size_t>(width) + 7u) / 8u;
        if (pitch < minimumPitch) { rgba.clear(); return false; }
        const size_t xorStart = static_cast<size_t>(height) * pitch;
        for (uint32_t y = 0; y < height; ++y) {
            for (uint32_t x = 0; x < width; ++x) {
                const uint8_t bit = static_cast<uint8_t>(0x80u >> (x & 7u));
                const bool andBit = (src[static_cast<size_t>(y) * pitch + x / 8u] & bit) != 0;
                const bool xorBit = (src[xorStart + static_cast<size_t>(y) * pitch + x / 8u] & bit) != 0;
                uint8_t* out = rgba.data() + (static_cast<size_t>(y) * width + x) * 4u;
                out[0] = andBit ? 255 : 0;
                out[1] = xorBit ? 255 : 0;
                out[2] = 0;
                out[3] = 255;
            }
        }
        return true;
    }

    rgba.clear();
    return false;
}

bool CursorCompositor::UpdateShape(ID3D11Device* device, const DXGI_OUTDUPL_POINTER_SHAPE_INFO& info,
                                   const void* bytes, size_t byteCount) {
    shape_view_.Reset();
    shape_info_ = {};
    std::vector<uint8_t> rgba;
    uint32_t width = 0, height = 0;
    if (!device || !DecodeShape(info, bytes, byteCount, rgba, width, height)) return false;

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA data{};
    data.pSysMem = rgba.data();
    data.SysMemPitch = width * 4u;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    HRESULT hr = device->CreateTexture2D(&desc, &data, &texture);
    if (FAILED(hr)) return false;
    hr = device->CreateShaderResourceView(texture.Get(), nullptr, &shape_view_);
    if (FAILED(hr)) return false;

    shape_info_ = info;
    shape_info_.Width = width;
    shape_info_.Height = height;
    shape_info_.Pitch = width * 4u;
    return true;
}

void CursorCompositor::UpdatePosition(const DXGI_OUTDUPL_POINTER_POSITION& position) {
    visible_ = position.Visible != FALSE;
    top_left_ = position.Position;
}

bool CursorCompositor::UpdateConstantBuffer(ID3D11DeviceContext* context,
                                            uint32_t frameWidth, uint32_t frameHeight,
                                            uint32_t sourceWidth, uint32_t sourceHeight,
                                            DXGI_MODE_ROTATION rotation) {
    if (!context || !params_buffer_) return false;
    CursorShaderParams params{};
    params.type = shape_info_.Type;
    params.width = shape_info_.Width;
    params.height = shape_info_.Height;
    params.left = top_left_.x;
    params.top = top_left_.y;
    params.frame_width = frameWidth;
    params.frame_height = frameHeight;
    params.source_width = sourceWidth;
    params.source_height = sourceHeight;
    params.rotation = static_cast<uint32_t>(rotation);
    const int64_t right = static_cast<int64_t>(params.left) + params.width;
    const int64_t bottom = static_cast<int64_t>(params.top) + params.height;
    const bool intersects = params.left < static_cast<int64_t>(sourceWidth) && params.top < static_cast<int64_t>(sourceHeight) &&
                            right > 0 && bottom > 0;
    params.enabled = enabled_ && visible_ && shape_view_ && intersects && frameWidth && frameHeight && sourceWidth && sourceHeight;

    D3D11_MAPPED_SUBRESOURCE mapped{};
    const HRESULT hr = context->Map(params_buffer_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
    if (FAILED(hr)) return false;
    std::memcpy(mapped.pData, &params, sizeof(params));
    context->Unmap(params_buffer_.Get(), 0);
    return true;
}

const char* CursorCompositor::ShaderSource() { return kCursorShader; }

} // namespace tetherxdr

// Offline D3D11 test for the same cursor shader and shape decoder used by capture.
#include "capture/cursor_compositor.h"
#include "capture/remote_cursor_activity.h"

#include <d3dcompiler.h>
#include <wrl/client.h>

#include <array>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;
using namespace tetherxdr;

namespace {
constexpr uint32_t kWidth = 8;
constexpr uint32_t kHeight = 6;
constexpr std::array<uint8_t, 4> kDesktop{40, 80, 120, 255};

bool CreateDevice(ComPtr<ID3D11Device>& device, ComPtr<ID3D11DeviceContext>& context) {
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                   levels, ARRAYSIZE(levels), D3D11_SDK_VERSION, &device, nullptr, &context);
    if (hr == E_INVALIDARG) {
        const D3D_FEATURE_LEVEL fallback[] = {D3D_FEATURE_LEVEL_11_0};
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                               fallback, ARRAYSIZE(fallback), D3D11_SDK_VERSION, &device, nullptr, &context);
    }
    if (FAILED(hr)) std::cerr << "WARP D3D11 device creation failed: 0x" << std::hex << hr << std::dec << '\n';
    return SUCCEEDED(hr);
}

bool CreateInput(ID3D11Device* device, ComPtr<ID3D11ShaderResourceView>& view) {
    std::vector<uint8_t> pixels(static_cast<size_t>(kWidth) * kHeight * 4u);
    for (size_t i = 0; i < pixels.size(); i += 4) std::memcpy(pixels.data() + i, kDesktop.data(), 4);
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = kWidth; desc.Height = kHeight; desc.MipLevels = 1; desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE; desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem = pixels.data(); init.SysMemPitch = kWidth * 4u;
    ComPtr<ID3D11Texture2D> texture;
    if (FAILED(device->CreateTexture2D(&desc, &init, &texture))) return false;
    return SUCCEEDED(device->CreateShaderResourceView(texture.Get(), nullptr, &view));
}

bool CompileTestShader(ID3D11Device* device, ComPtr<ID3D11ComputeShader>& shader) {
    const std::string source = std::string(CursorCompositor::ShaderSource()) + R"(
Texture2D<float4> desktopTexture : register(t0);
RWTexture2D<float4> resultTexture : register(u0);
[numthreads(1, 1, 1)]
void TestMain(uint3 tid : SV_DispatchThreadID) {
    float3 rgb = desktopTexture.Load(int3(tid.xy, 0)).rgb;
    resultTexture[tid.xy] = float4(CompositeCursor(rgb, tid.xy), 1.0);
}
)";
    ComPtr<ID3DBlob> bytecode, errors;
    HRESULT hr = D3DCompile(source.data(), source.size(), "cursor_compositor_smoke.hlsl", nullptr, nullptr,
                            "TestMain", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &bytecode, &errors);
    if (FAILED(hr)) {
        if (errors) std::cerr << static_cast<const char*>(errors->GetBufferPointer()) << '\n';
        return false;
    }
    return SUCCEEDED(device->CreateComputeShader(bytecode->GetBufferPointer(), bytecode->GetBufferSize(), nullptr, &shader));
}

bool CheckPixel(const std::vector<uint8_t>& pixels, uint32_t x, uint32_t y,
                std::array<uint8_t, 3> expected, const char* label) {
    const size_t offset = (static_cast<size_t>(y) * kWidth + x) * 4u;
    bool ok = true;
    for (size_t c = 0; c < expected.size(); ++c) {
        const int diff = std::abs(static_cast<int>(pixels[offset + c]) - expected[c]);
        if (diff > 1) ok = false;
    }
    if (!ok) std::cerr << label << " pixel mismatch at " << x << ',' << y << " got="
                       << static_cast<int>(pixels[offset]) << ',' << static_cast<int>(pixels[offset + 1]) << ','
                       << static_cast<int>(pixels[offset + 2]) << '\n';
    return ok;
}

bool Render(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11ComputeShader* shader,
            ID3D11ShaderResourceView* input, CursorCompositor& cursor, std::vector<uint8_t>& pixels,
            uint32_t frameWidth = kWidth, uint32_t frameHeight = kHeight) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = frameWidth; desc.Height = frameHeight; desc.MipLevels = 1; desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT; desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    ComPtr<ID3D11Texture2D> output;
    ComPtr<ID3D11UnorderedAccessView> outputView;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &output)) ||
        FAILED(device->CreateUnorderedAccessView(output.Get(), nullptr, &outputView))) return false;

    desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = 0; desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging)) ||
        !cursor.UpdateConstantBuffer(context, frameWidth, frameHeight, kWidth, kHeight)) return false;

    ID3D11ShaderResourceView* srvs[] = {input, cursor.GetShapeView()};
    ID3D11Buffer* cb = cursor.GetConstantBuffer();
    ID3D11UnorderedAccessView* uavs[] = {outputView.Get()};
    context->CSSetShaderResources(0, ARRAYSIZE(srvs), srvs);
    context->CSSetConstantBuffers(1, 1, &cb);
    context->CSSetUnorderedAccessViews(0, ARRAYSIZE(uavs), uavs, nullptr);
    context->CSSetShader(shader, nullptr, 0);
    context->Dispatch(frameWidth, frameHeight, 1);
    ID3D11ShaderResourceView* nullSrvs[] = {nullptr, nullptr};
    ID3D11UnorderedAccessView* nullUavs[] = {nullptr};
    context->CSSetUnorderedAccessViews(0, ARRAYSIZE(nullUavs), nullUavs, nullptr);
    context->CSSetShaderResources(0, ARRAYSIZE(nullSrvs), nullSrvs);
    context->CSSetShader(nullptr, nullptr, 0);
    context->CopyResource(staging.Get(), output.Get());
    context->Flush();

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
    pixels.resize(static_cast<size_t>(frameWidth) * frameHeight * 4u);
    for (uint32_t y = 0; y < frameHeight; ++y) {
        std::memcpy(pixels.data() + static_cast<size_t>(y) * frameWidth * 4u,
                    static_cast<const uint8_t*>(mapped.pData) + static_cast<size_t>(y) * mapped.RowPitch,
                    static_cast<size_t>(frameWidth) * 4u);
    }
    context->Unmap(staging.Get(), 0);
    return true;
}

bool RunChecks() {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    if (!CreateDevice(device, context)) return false;
    ComPtr<ID3D11ComputeShader> shader;
    ComPtr<ID3D11ShaderResourceView> input;
    if (!CompileTestShader(device.Get(), shader) || !CreateInput(device.Get(), input)) return false;
    CursorCompositor cursor;
    if (!cursor.Initialize(device.Get())) return false;
    std::vector<uint8_t> rendered;
    bool ok = true;

    RemoteCursorActivity activity;
    activity.SetPersistent(true);
    ok &= activity.IsPersistent() && activity.IsActive(1);
    activity.SetPersistent(false);
    ok &= !activity.IsActive(1);
    ok &= !activity.IsActive(1'000'000);
    activity.Notify(1'000'000);
    ok &= activity.IsActive(1'000'000) && activity.IsActive(1'999'999);
    ok &= !activity.IsActive(2'000'000);
    activity.Notify(3'000'000);
    ok &= activity.IsActive(3'500'000);
    activity.Clear();
    ok &= !activity.IsActive(3'500'000);
    if (!ok) std::cerr << "remote mouse activity timer failed\n";

    DXGI_OUTDUPL_POINTER_SHAPE_INFO color{};
    color.Width = 2; color.Height = 1; color.Pitch = 8; color.HotSpot = POINT{1, 0};
    color.Type = DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR;
    const std::array<uint8_t, 8> colorBgra{0, 0, 255, 255, 255, 0, 0, 128};
    ok &= cursor.UpdateShape(device.Get(), color, colorBgra.data(), colorBgra.size());
    cursor.UpdatePosition(DXGI_OUTDUPL_POINTER_POSITION{POINT{2, 1}, TRUE});
    ok &= Render(device.Get(), context.Get(), shader.Get(), input.Get(), cursor, rendered);
    ok &= CheckPixel(rendered, 2, 1, {255, 0, 0}, "color shape/hotspot top-left");
    ok &= CheckPixel(rendered, 1, 1, {40, 80, 120}, "hotspot was not subtracted");
    ok &= CheckPixel(rendered, 3, 1, {20, 40, 188}, "color alpha blend");
    ok &= CheckPixel(rendered, 0, 0, {40, 80, 120}, "color cursor outside shape");

    cursor.SetEnabled(false);
    ok &= Render(device.Get(), context.Get(), shader.Get(), input.Get(), cursor, rendered);
    ok &= CheckPixel(rendered, 2, 1, {40, 80, 120}, "disabled remote mouse cursor preserves desktop pixel");
    cursor.SetEnabled(true);
    ok &= Render(device.Get(), context.Get(), shader.Get(), input.Get(), cursor, rendered);
    ok &= CheckPixel(rendered, 2, 1, {255, 0, 0}, "cursor overlay restored after remote mouse idle");

    // Re-running against the unchanged desktop with only position changed
    // exercises the pointer-only update path used by DXGI static desktops.
    cursor.UpdatePosition(DXGI_OUTDUPL_POINTER_POSITION{POINT{4, 3}, TRUE});
    ok &= Render(device.Get(), context.Get(), shader.Get(), input.Get(), cursor, rendered);
    ok &= CheckPixel(rendered, 2, 1, {40, 80, 120}, "old pointer location cleared by fresh desktop");
    ok &= CheckPixel(rendered, 4, 3, {255, 0, 0}, "pointer-only move on static desktop");

    // The cursor is specified in source/output pixels while the encoded frame
    // can be scaled. Verify the shader maps encoded pixel centers back to the
    // correct source pixel instead of scaling the cursor twice.
    cursor.UpdatePosition(DXGI_OUTDUPL_POINTER_POSITION{POINT{1, 1}, TRUE});
    ok &= Render(device.Get(), context.Get(), shader.Get(), input.Get(), cursor, rendered, 4, 3);
    if (rendered.size() != 4u * 3u * 4u) {
        std::cerr << "scaled frame dimensions mismatch\n";
        ok = false;
    } else {
        const size_t scaledOffset = 0;
        if (rendered[scaledOffset] != 255 || rendered[scaledOffset + 1] != 0 || rendered[scaledOffset + 2] != 0) {
            std::cerr << "scaled cursor pixel mismatch at 0,0 got=" << static_cast<int>(rendered[0]) << ','
                      << static_cast<int>(rendered[1]) << ',' << static_cast<int>(rendered[2]) << '\n';
            ok = false;
        }
    }

    DXGI_OUTDUPL_POINTER_SHAPE_INFO masked{};
    masked.Width = 2; masked.Height = 1; masked.Pitch = 8;
    masked.Type = DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR;
    const std::array<uint8_t, 8> maskedBgra{0, 255, 0, 0, 255, 255, 255, 255};
    ok &= cursor.UpdateShape(device.Get(), masked, maskedBgra.data(), maskedBgra.size());
    cursor.UpdatePosition(DXGI_OUTDUPL_POINTER_POSITION{POINT{1, 2}, TRUE});
    ok &= Render(device.Get(), context.Get(), shader.Get(), input.Get(), cursor, rendered);
    ok &= CheckPixel(rendered, 1, 2, {0, 255, 0}, "masked-color replacement");
    ok &= CheckPixel(rendered, 2, 2, {215, 175, 135}, "masked-color XOR");

    DXGI_OUTDUPL_POINTER_SHAPE_INFO mono{};
    mono.Width = 4; mono.Height = 2; mono.Pitch = 1;
    mono.Type = DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME;
    const std::array<uint8_t, 2> monoMasks{0x30, 0x50}; // AND row then XOR row, MSB first
    ok &= cursor.UpdateShape(device.Get(), mono, monoMasks.data(), monoMasks.size());
    cursor.UpdatePosition(DXGI_OUTDUPL_POINTER_POSITION{POINT{0, 0}, TRUE});
    ok &= Render(device.Get(), context.Get(), shader.Get(), input.Get(), cursor, rendered);
    ok &= CheckPixel(rendered, 0, 0, {0, 0, 0}, "monochrome black");
    ok &= CheckPixel(rendered, 1, 0, {255, 255, 255}, "monochrome white");
    ok &= CheckPixel(rendered, 2, 0, {40, 80, 120}, "monochrome transparent");
    ok &= CheckPixel(rendered, 3, 0, {215, 175, 135}, "monochrome invert");

    cursor.UpdatePosition(DXGI_OUTDUPL_POINTER_POSITION{POINT{-1, 0}, TRUE});
    ok &= Render(device.Get(), context.Get(), shader.Get(), input.Get(), cursor, rendered);
    ok &= CheckPixel(rendered, 0, 0, {255, 255, 255}, "negative-edge clipping");
    cursor.UpdatePosition(DXGI_OUTDUPL_POINTER_POSITION{POINT{0, 0}, FALSE});
    ok &= Render(device.Get(), context.Get(), shader.Get(), input.Get(), cursor, rendered);
    ok &= CheckPixel(rendered, 0, 0, {40, 80, 120}, "hidden cursor outside target output");
    cursor.UpdatePosition(DXGI_OUTDUPL_POINTER_POSITION{POINT{static_cast<LONG>(kWidth), static_cast<LONG>(kHeight)}, TRUE});
    ok &= Render(device.Get(), context.Get(), shader.Get(), input.Get(), cursor, rendered);
    ok &= CheckPixel(rendered, kWidth - 1, kHeight - 1, {40, 80, 120}, "fully outside output");
    return ok;
}
} // namespace

int main() {
    const bool ok = RunChecks();
    std::cout << (ok ? "cursor compositor smoke passed\n" : "cursor compositor smoke failed\n");
    return ok ? 0 : 1;
}

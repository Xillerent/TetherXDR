#include "encode/nvenc_encoder.h"

#include <windows.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;
using tetherxdr::DualEncodedResult;
using tetherxdr::DualNvEncEngine;

namespace {
constexpr uint16_t kWidth = 2420;
constexpr uint16_t kHeight = 1668;
constexpr uint16_t kFps = 120;

std::string HrText(HRESULT hr) {
    char buf[16]{};
    sprintf_s(buf, "0x%08X", static_cast<unsigned int>(hr));
    return buf;
}

bool CreateNvidiaDevice(ComPtr<ID3D11Device>& device, ComPtr<ID3D11DeviceContext>& context) {
    ComPtr<IDXGIFactory1> factory;
    HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    if (FAILED(hr)) {
        std::cerr << "CreateDXGIFactory1 failed: " << HrText(hr) << '\n';
        return false;
    }

    for (UINT index = 0;; ++index) {
        ComPtr<IDXGIAdapter1> adapter;
        hr = factory->EnumAdapters1(index, &adapter);
        if (hr == DXGI_ERROR_NOT_FOUND) break;
        if (FAILED(hr)) continue;

        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(adapter->GetDesc1(&desc)) || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) || desc.VendorId != 0x10DE)
            continue;

        D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
        UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
        hr = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags,
            levels, ARRAYSIZE(levels), D3D11_SDK_VERSION, &device, nullptr, &context);
        if (hr == E_INVALIDARG) {
            const D3D_FEATURE_LEVEL fallback[] = { D3D_FEATURE_LEVEL_11_0 };
            hr = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags,
                fallback, ARRAYSIZE(fallback), D3D11_SDK_VERSION, &device, nullptr, &context);
        }
        if (FAILED(hr)) {
            std::cerr << "Found NVIDIA adapter but D3D11 device creation failed: " << HrText(hr) << '\n';
            return false;
        }
        std::wcout << L"Using NVIDIA D3D11 adapter: " << desc.Description << L" (vendor 0x"
                   << std::hex << desc.VendorId << L", device 0x" << desc.DeviceId << std::dec << L")\n";
        return true;
    }

    std::cerr << "No hardware adapter with NVIDIA vendor ID 0x10DE was found.\n";
    return false;
}

std::vector<uint16_t> MakeP010(uint16_t width, uint16_t height) {
    const size_t lumaSamples = static_cast<size_t>(width) * height;
    const size_t chromaSamples = static_cast<size_t>(width) * height / 2;
    std::vector<uint16_t> pixels(lumaSamples + chromaSamples);
    for (size_t i = 0; i < lumaSamples; ++i) {
        // Smooth, non-constant legal-range luma pattern, stored in P010's high 10 bits.
        const uint16_t code = static_cast<uint16_t>(64 + ((i / width + i % width) % 876));
        pixels[i] = static_cast<uint16_t>(code << 6);
    }
    for (size_t i = 0; i < chromaSamples; i += 2) {
        const uint16_t cb = static_cast<uint16_t>(512 + ((i / 2) % 96));
        const uint16_t cr = static_cast<uint16_t>(512 - ((i / 2) % 96));
        pixels[lumaSamples + i] = static_cast<uint16_t>(cb << 6);
        pixels[lumaSamples + i + 1] = static_cast<uint16_t>(cr << 6);
    }
    return pixels;
}

bool CreateSyntheticP010(ID3D11Device* device, uint16_t width, uint16_t height,
                         ComPtr<ID3D11Texture2D>& texture) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_P010;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;

    auto pixels = MakeP010(width, height);
    D3D11_SUBRESOURCE_DATA initial{};
    initial.pSysMem = pixels.data();
    initial.SysMemPitch = static_cast<UINT>(width) * sizeof(uint16_t);
    initial.SysMemSlicePitch = static_cast<UINT>(pixels.size() * sizeof(uint16_t));
    const HRESULT hr = device->CreateTexture2D(&desc, &initial, &texture);
    if (FAILED(hr)) {
        std::cerr << "CreateTexture2D(P010 " << width << 'x' << height << ") failed: " << HrText(hr) << '\n';
        return false;
    }
    return true;
}

struct NalSummary {
    bool vps = false;
    bool sps = false;
    bool pps = false;
    bool idr = false;
};

NalSummary ScanHevcAnnexB(const std::vector<uint8_t>& bytes) {
    NalSummary summary{};
    for (size_t i = 0; i + 4 < bytes.size();) {
        size_t prefix = 0;
        if (bytes[i] == 0 && bytes[i + 1] == 0 && bytes[i + 2] == 1) prefix = 3;
        else if (i + 4 < bytes.size() && bytes[i] == 0 && bytes[i + 1] == 0 &&
                 bytes[i + 2] == 0 && bytes[i + 3] == 1) prefix = 4;
        if (!prefix) { ++i; continue; }

        const size_t header = i + prefix;
        if (header + 1 < bytes.size()) {
            const uint8_t type = static_cast<uint8_t>((bytes[header] >> 1) & 0x3F);
            summary.vps |= type == 32;
            summary.sps |= type == 33;
            summary.pps |= type == 34;
            summary.idr |= type == 19 || type == 20;
        }
        i = header + 2;
    }
    return summary;
}

bool WriteBytes(const std::filesystem::path& path, const std::vector<uint8_t>& data, bool append) {
    std::ofstream out(path, std::ios::binary | (append ? std::ios::app : std::ios::trunc));
    if (!out) {
        std::cerr << "Cannot open output stream: " << path.string() << '\n';
        return false;
    }
    out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    if (!out) {
        std::cerr << "Failed writing output stream: " << path.string() << '\n';
        return false;
    }
    return true;
}

bool RunMode(ID3D11Device* device, bool dual, const std::filesystem::path& outputDir) {
    const char* name = dual ? "dual" : "single";
    std::cout << "\n=== " << name << " NVENC smoke test ===\n";

    ComPtr<ID3D11Texture2D> base, chroma;
    if (!CreateSyntheticP010(device, kWidth, kHeight, base)) return false;
    if (dual && !CreateSyntheticP010(device, kWidth, static_cast<uint16_t>(kHeight * 2), chroma)) return false;

    DualNvEncEngine encoder;
    if (!encoder.Initialize(device, kWidth, kHeight, kFps, 180, dual)) {
        std::cerr << "Encoder initialization failed: " << encoder.LastError() << '\n';
        return false;
    }

    bool ok = true;
    for (int frame = 0; frame < 3; ++frame) {
        // Explicitly force the initial and third pictures to IDR; leave frame 2 inter.
        const bool forceIdr = frame == 0 || frame == 2;
        DualEncodedResult result{};
        if (!encoder.EncodeFrame(base.Get(), chroma.Get(), forceIdr, result)) {
            std::cerr << "EncodeFrame " << (frame + 1) << " failed: " << encoder.LastError() << '\n';
            ok = false;
            break;
        }

        const bool expectedIdr = forceIdr;
        const NalSummary baseNals = ScanHevcAnnexB(result.base_bitstream);
        const bool baseValid = !result.base_bitstream.empty() && result.is_keyframe == expectedIdr &&
            baseNals.idr == expectedIdr && (!expectedIdr || (baseNals.vps && baseNals.sps && baseNals.pps));
        std::cout << "frame " << (frame + 1) << (forceIdr ? " forced-IDR" : " inter")
                  << ": base bytes=" << result.base_bitstream.size()
                  << " IDR=" << baseNals.idr << " VPS/SPS/PPS=" << baseNals.vps << '/' << baseNals.sps << '/' << baseNals.pps
                  << " encoder-keyframe=" << result.is_keyframe << '\n';
        if (!baseValid) {
            std::cerr << "Base stream failed expected HEVC NAL/keyframe checks.\n";
            ok = false;
        }

        if (dual) {
            const NalSummary chromaNals = ScanHevcAnnexB(result.chroma_bitstream);
            const bool chromaValid = !result.chroma_bitstream.empty() && chromaNals.idr == expectedIdr &&
                (!expectedIdr || (chromaNals.vps && chromaNals.sps && chromaNals.pps));
            std::cout << "           chroma bytes=" << result.chroma_bitstream.size()
                      << " IDR=" << chromaNals.idr << " VPS/SPS/PPS=" << chromaNals.vps << '/'
                      << chromaNals.sps << '/' << chromaNals.pps << '\n';
            if (!chromaValid) {
                std::cerr << "Chroma stream failed expected HEVC NAL/pair checks.\n";
                ok = false;
            }
        } else if (!result.chroma_bitstream.empty()) {
            std::cerr << "Single-stream mode unexpectedly produced a chroma bitstream.\n";
            ok = false;
        }

        if (!outputDir.empty()) {
            const std::string suffix = dual ? "_dual" : "_single";
            const bool writeOk = WriteBytes(outputDir / ("base" + suffix + ".hevc"), result.base_bitstream, frame != 0) &&
                (!dual || WriteBytes(outputDir / ("chroma" + suffix + ".hevc"), result.chroma_bitstream, frame != 0));
            if (!writeOk) ok = false;
        }
    }

    encoder.Shutdown();
    return ok;
}

void CheckP010UavViews(ID3D11Device* device) {
    std::cout << "\n=== P010 conversion-view capability check (diagnostic only) ===\n";
    UINT support = 0;
    HRESULT hr = device->CheckFormatSupport(DXGI_FORMAT_P010, &support);
    if (FAILED(hr)) {
        std::cout << "CheckFormatSupport(P010) failed: " << HrText(hr) << '\n';
    } else {
        std::cout << "P010 format support flags: 0x" << std::hex << support << std::dec
                  << "; UAV typed store bit=" << ((support & D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW) != 0) << '\n';
    }

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = 64; desc.Height = 64; desc.MipLevels = 1; desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_P010; desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> texture;
    hr = device->CreateTexture2D(&desc, nullptr, &texture);
    if (FAILED(hr)) {
        std::cout << "P010 texture with UAV/SRV bind flags: unsupported (" << HrText(hr) << ")\n";
        return;
    }

    D3D11_UNORDERED_ACCESS_VIEW_DESC view{};
    view.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
    view.Format = DXGI_FORMAT_R16_UNORM;
    ComPtr<ID3D11UnorderedAccessView> y;
    const HRESULT yHr = device->CreateUnorderedAccessView(texture.Get(), &view, &y);
    view.Format = DXGI_FORMAT_R16G16_UNORM;
    ComPtr<ID3D11UnorderedAccessView> uv;
    const HRESULT uvHr = device->CreateUnorderedAccessView(texture.Get(), &view, &uv);
    std::cout << "P010 -> R16_UNORM luma UAV: " << (SUCCEEDED(yHr) ? "supported" : HrText(yHr)) << '\n'
              << "P010 -> R16G16_UNORM UV UAV: " << (SUCCEEDED(uvHr) ? "supported" : HrText(uvHr)) << '\n';
}
} // namespace

int main(int argc, char** argv) {
    std::filesystem::path outputDir;
    if (argc == 3 && std::string(argv[1]) == "--out") {
        outputDir = std::filesystem::path(argv[2]);
        std::error_code ec;
        std::filesystem::create_directories(outputDir, ec);
        if (ec) {
            std::cerr << "Cannot create output directory: " << ec.message() << '\n';
            return 2;
        }
    } else if (argc != 1) {
        std::cerr << "Usage: tetherxdr_gpu_smoke [--out <directory>]\n";
        return 2;
    }

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    if (!CreateNvidiaDevice(device, context)) return 3;
    CheckP010UavViews(device.Get());

    const bool singleOk = RunMode(device.Get(), false, outputDir);
    const bool dualOk = RunMode(device.Get(), true, outputDir);
    if (!singleOk || !dualOk) {
        std::cerr << "GPU smoke test FAILED.\n";
        return 1;
    }
    std::cout << "GPU smoke test PASSED for single and dual streams.\n";
    if (!outputDir.empty()) std::cout << "HEVC elementary streams: " << outputDir.string() << '\n';
    return 0;
}

#include "encode/nvenc_bitrate.h"
#include "encode/nvenc_encoder.h"

#include <windows.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <array>
#include <iostream>
#include <limits>

using Microsoft::WRL::ComPtr;
using namespace tetherxdr;

static_assert(AllocateNvencBitrate(1000, true).base_bps == 333000);
static_assert(AllocateNvencBitrate(100, false).base_bps == 100000);
static_assert(AllocateNvencBitrate(1000, true).chroma_bps == 667000);
static_assert(AllocateNvencBitrate(5000000, true).chroma_bps == 3333334000u);
static_assert(AllocateNvencBitrate(5000000, false).base_bps == 4294967000u);
static_assert(AllocateNvencBitrate(UINT32_MAX, true).total_kbps == 5000000);

static bool Texture(ID3D11Device* device, UINT w, UINT h, DXGI_FORMAT format,
                    ComPtr<ID3D11Texture2D>& texture) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = w; desc.Height = h; desc.MipLevels = 1; desc.ArraySize = 1;
    desc.Format = format; desc.SampleDesc.Count = 1; desc.Usage = D3D11_USAGE_DEFAULT;
    return SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &texture));
}

static bool Run(ID3D11Device* device, bool dual, bool h264, uint32_t initial = 1000) {
    constexpr UINT width = 1920, height = 1080, fps = 120;
    ComPtr<ID3D11Texture2D> base, chroma;
    const auto format = h264 ? DXGI_FORMAT_NV12 : DXGI_FORMAT_P010;
    if (!Texture(device, width, height, format, base) ||
        (dual && !Texture(device, width, height * 2, format, chroma))) return false;
    DualNvEncEngine enc;
    if (!enc.Initialize(device, width, height, fps, initial, dual, h264)) {
        std::cerr << "init " << enc.LastError() << '\n'; return false;
    }
    std::cout << "mode=" << (dual ? "dual" : h264 ? "h264" : "hevc")
              << " initial=" << initial << " actual=" << enc.BitrateKbps() << '\n';
    DualEncodedResult initialFrame;
    if (!enc.EncodeFrame(base.Get(), chroma.Get(), true, initialFrame) || initialFrame.base_bitstream.empty() ||
        (dual && initialFrame.chroma_bitstream.empty())) {
        std::cerr << "initial encode " << enc.LastError() << '\n'; return false;
    }
    for (uint32_t target : std::array<uint32_t, 8>{1000, 200000, 1000000, 3000000, 5000000, 100000, 1000, 100}) {
        const uint32_t before = enc.BitrateKbps();
        const bool changed = enc.SetBitrateKbps(target);
        const uint32_t actual = enc.BitrateKbps();
        std::cout << "requested=" << target << " actual=" << actual << " changed=" << changed << '\n';
        if (!changed) std::cerr << enc.LastError() << '\n';
        if (actual < 100 || (actual > target && changed) || (!changed && actual != before) ||
            (target <= 200000 && !changed)) return false;
        DualEncodedResult frame;
        if (!enc.EncodeFrame(base.Get(), chroma.Get(), true, frame) || frame.base_bitstream.empty() ||
            (dual && frame.chroma_bitstream.empty())) {
            std::cerr << "encode " << enc.LastError() << '\n'; return false;
        }
    }
    return true;
}

int main() {
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return 2;
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(i, &adapter) == DXGI_ERROR_NOT_FOUND) break;
        DXGI_ADAPTER_DESC1 desc{};
        if (!adapter || FAILED(adapter->GetDesc1(&desc)) || desc.VendorId != 0x10de) continue;
        ComPtr<ID3D11Device> device;
        if (FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
              D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT,
              nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr))) return 3;
        const bool ok = Run(device.Get(), true, false) && Run(device.Get(), false, false) && Run(device.Get(), false, true) &&
                        Run(device.Get(), true, false, 5000000) && Run(device.Get(), false, false, 5000000) &&
                        Run(device.Get(), false, true, 5000000);
        return ok ? 0 : 1;
    }
    return 4;
}

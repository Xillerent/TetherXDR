#include "capture/system_cursor_image.h"

#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <limits>
#include <memory>
#include <type_traits>
#include <vector>

namespace tetherxdr {
namespace {
using Microsoft::WRL::ComPtr;
constexpr uint32_t kMaxDimension = 256;
constexpr size_t kMaxPngBytes = 60u * 1024u - 32u - 16u;

struct ComApartment {
    HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ~ComApartment() { if (SUCCEEDED(result)) CoUninitialize(); }
    bool usable() const { return SUCCEEDED(result) || result == RPC_E_CHANGED_MODE; }
};

bool DrawOnBackground(HCURSOR cursor, uint32_t width, uint32_t height, uint8_t background,
                      std::vector<uint8_t>& bgra, UINT animationStep = 0) {
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = static_cast<LONG>(width);
    info.bmiHeader.biHeight = -static_cast<LONG>(height);
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HDC screen = GetDC(nullptr);
    if (!screen) return false;
    HBITMAP dib = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    HDC dc = dib ? CreateCompatibleDC(screen) : nullptr;
    bool ok = false;
    if (dib && dc && bits) {
        const size_t bytes = static_cast<size_t>(width) * height * 4u;
        auto* pixels = static_cast<uint8_t*>(bits);
        for (size_t i = 0; i < bytes; i += 4) {
            pixels[i] = pixels[i + 1] = pixels[i + 2] = background;
            pixels[i + 3] = 255;
        }
        HGDIOBJ previous = SelectObject(dc, dib);
        if (previous && previous != HGDI_ERROR) {
            ok = DrawIconEx(dc, 0, 0, cursor, width, height, animationStep, nullptr, DI_NORMAL) != FALSE;
            SelectObject(dc, previous);
        }
        if (ok) bgra.assign(pixels, pixels + bytes);
    }
    if (dc) DeleteDC(dc);
    if (dib) DeleteObject(dib);
    ReleaseDC(nullptr, screen);
    return ok;
}

bool EncodePng(uint32_t width, uint32_t height, const std::vector<uint8_t>& rgba,
               std::vector<uint8_t>& png) {
    ComPtr<IWICImagingFactory> factory;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&factory));
    if (FAILED(hr)) return false;
    IStream* rawStream = nullptr;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &rawStream))) return false;
    ComPtr<IStream> stream;
    stream.Attach(rawStream);
    ComPtr<IWICBitmapEncoder> encoder;
    if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) ||
        FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache))) return false;
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> properties;
    if (FAILED(encoder->CreateNewFrame(&frame, &properties)) || FAILED(frame->Initialize(properties.Get())) ||
        FAILED(frame->SetSize(width, height))) return false;
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(frame->SetPixelFormat(&format)) || format != GUID_WICPixelFormat32bppBGRA) return false;
    std::vector<uint8_t> bgra(rgba.size());
    for (size_t i = 0; i < rgba.size(); i += 4) {
        bgra[i] = rgba[i + 2]; bgra[i + 1] = rgba[i + 1];
        bgra[i + 2] = rgba[i]; bgra[i + 3] = rgba[i + 3];
    }
    if (FAILED(frame->WritePixels(height, width * 4u, static_cast<UINT>(bgra.size()), bgra.data())) ||
        FAILED(frame->Commit()) || FAILED(encoder->Commit())) return false;
    STATSTG stat{};
    if (FAILED(stream->Stat(&stat, STATFLAG_NONAME)) || stat.cbSize.QuadPart > kMaxPngBytes) return false;
    LARGE_INTEGER zero{};
    if (FAILED(stream->Seek(zero, STREAM_SEEK_SET, nullptr))) return false;
    png.resize(static_cast<size_t>(stat.cbSize.QuadPart));
    ULONG read = 0;
    return SUCCEEDED(stream->Read(png.data(), static_cast<ULONG>(png.size()), &read)) && read == png.size();
}
} // namespace

bool ReadSystemCursorImage(HCURSOR handle, SystemCursorImage& out) {
    out = {};
    if (!handle) return false;
    ComApartment apartment;
    if (!apartment.usable()) return false;
    if (handle == LoadCursorW(nullptr, IDC_WAIT) || handle == LoadCursorW(nullptr, IDC_APPSTARTING)) return false;
    ICONINFO icon{};
    if (!GetIconInfo(handle, &icon)) return false;
    struct IconBitmapCleanup {
        ICONINFO& icon;
        ~IconBitmapCleanup() { if (icon.hbmColor) DeleteObject(icon.hbmColor); if (icon.hbmMask) DeleteObject(icon.hbmMask); }
    } cleanup{icon};
    if (icon.fIcon) return false;
    HBITMAP source = icon.hbmColor ? icon.hbmColor : icon.hbmMask;
    BITMAP bitmap{};
    if (!source || GetObjectW(source, sizeof(bitmap), &bitmap) != sizeof(bitmap)) return false;
    uint32_t width = static_cast<uint32_t>(bitmap.bmWidth);
    uint32_t height = static_cast<uint32_t>(bitmap.bmHeight);
    if (!icon.hbmColor) {
        if (height < 2 || (height & 1u)) return false;
        height /= 2;
    }
    if (!width || !height || width > kMaxDimension || height > kMaxDimension ||
        icon.xHotspot >= width || icon.yHotspot >= height) return false;

    // Reconstruct straight RGBA from DrawIconEx samples over black and white.
    // Source-over pixels obey equal channel deltas; destination-dependent XOR/invert pixels do not.
    std::vector<uint8_t> black, white;
    if (!DrawOnBackground(handle, width, height, 0, black) ||
        !DrawOnBackground(handle, width, height, 255, white)) return false;
    std::vector<uint8_t> nextAnimationFrame;
    if (!DrawOnBackground(handle, width, height, 0, nextAnimationFrame, 1) || nextAnimationFrame != black) return false;
    std::vector<uint8_t> rgba(black.size());
    for (size_t i = 0; i < black.size(); i += 4) {
        int delta[3];
        for (int c = 0; c != 3; ++c) delta[c] = static_cast<int>(white[i + c]) - black[i + c];
        if (delta[0] < -2 || delta[0] > 257 || std::abs(delta[0] - delta[1]) > 2 || std::abs(delta[0] - delta[2]) > 2) return false;
        const int alpha = std::clamp(255 - (delta[0] + delta[1] + delta[2] + 1) / 3, 0, 255);
        rgba[i + 3] = static_cast<uint8_t>(alpha);
        for (int c = 0; c != 3; ++c)
            rgba[i + c] = alpha ? static_cast<uint8_t>(std::clamp((static_cast<int>(black[i + c]) * 255 + alpha / 2) / alpha, 0, 255)) : 0;
    }
    if (!EncodePng(width, height, rgba, out.png)) { out = {}; return false; }
    out.width = static_cast<uint16_t>(width);
    out.height = static_cast<uint16_t>(height);
    out.hotspot_x = static_cast<uint16_t>(icon.xHotspot);
    out.hotspot_y = static_cast<uint16_t>(icon.yHotspot);
    return true;
}
} // namespace tetherxdr

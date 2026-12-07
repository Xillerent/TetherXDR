#include "capture/system_cursor_image.h"
#include "tetherxdr_protocol.h"

#include <wincodec.h>
#include <wrl/client.h>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;
using namespace tetherxdr;

bool CompareSourcePixels(HCURSOR cursor, uint32_t width, uint32_t height,
                         const std::vector<uint8_t>& decoded) {
    auto sample = [&](uint8_t bg, std::vector<uint8_t>& pixels) {
        BITMAPINFO info{}; info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER); info.bmiHeader.biWidth = static_cast<LONG>(width);
        info.bmiHeader.biHeight = -static_cast<LONG>(height); info.bmiHeader.biPlanes = 1; info.bmiHeader.biBitCount = 32; info.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr; HDC screen = GetDC(nullptr); if (!screen) return false;
        HBITMAP dib = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        HDC dc = dib ? CreateCompatibleDC(screen) : nullptr; bool ok = false;
        if (dib && dc && bits) {
            auto* p = static_cast<uint8_t*>(bits); const size_t n = static_cast<size_t>(width) * height * 4u;
            for (size_t i = 0; i < n; i += 4) p[i] = p[i + 1] = p[i + 2] = bg, p[i + 3] = 255;
            HGDIOBJ old = SelectObject(dc, dib);
            if (old && old != HGDI_ERROR) { ok = DrawIconEx(dc, 0, 0, cursor, width, height, 0, nullptr, DI_NORMAL) != FALSE; SelectObject(dc, old); }
            if (ok) pixels.assign(p, p + n);
        }
        if (dc) DeleteDC(dc); if (dib) DeleteObject(dib); ReleaseDC(nullptr, screen); return ok;
    };
    std::vector<uint8_t> black, white;
    if (!sample(0, black) || !sample(255, white)) return false;
    for (size_t i = 0; i < decoded.size(); i += 4) {
        uint8_t expected[4]{}; int d[3];
        for (int c = 0; c != 3; ++c) d[c] = static_cast<int>(white[i + c]) - black[i + c];
        if (std::abs(d[0] - d[1]) > 2 || std::abs(d[0] - d[2]) > 2) return false;
        const int a = std::clamp(255 - (d[0] + d[1] + d[2] + 1) / 3, 0, 255);
        expected[3] = static_cast<uint8_t>(a);
        for (int c = 0; c != 3; ++c) expected[c] = a ? static_cast<uint8_t>(std::clamp((static_cast<int>(black[i + c]) * 255 + a / 2) / a, 0, 255)) : 0;
        for (size_t c = 0; c != 4; ++c) if (decoded[i + c] != expected[c]) {
            std::cerr << "PNG DrawIconEx reference mismatch at pixel " << i / 4 << " channel " << c << '\n'; return false;
        }
    }
    return true;
}

int wmain(int argc, wchar_t** argv) {
    const bool exportArrow = argc == 3 && std::wstring(argv[1]) == L"--export-arrow";
    if (argc != 2 && !exportArrow) { std::wcerr << L"usage: tetherxdr_system_cursor_image <output-directory> | --export-arrow <payload.bin>\n"; return 2; }
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    struct ComCleanup { HRESULT hr; ~ComCleanup() { if (SUCCEEDED(hr)) CoUninitialize(); } } comCleanup{com};
    if (FAILED(com) && com != RPC_E_CHANGED_MODE) return 1;
    HCURSOR cursor = nullptr;
    if (exportArrow) cursor = LoadCursorW(nullptr, IDC_ARROW);
    else { CURSORINFO current{sizeof(current)}; if (GetCursorInfo(&current) && (current.flags & CURSOR_SHOWING)) cursor = current.hCursor; }
    if (!cursor) { std::cerr << "No requested system cursor is available\n"; return 1; }
    ICONINFO source{};
    if (!GetIconInfo(cursor, &source)) { return 1; }
    const uint32_t sourceX = source.xHotspot, sourceY = source.yHotspot;
    if (source.hbmColor) DeleteObject(source.hbmColor);
    if (source.hbmMask) DeleteObject(source.hbmMask);

    SystemCursorImage image;
    if (!ReadSystemCursorImage(cursor, image)) {
        std::cerr << "Requested system cursor is unsupported by the PNG extractor\n";
        return 1;
    }
    if (image.hotspot_x != sourceX || image.hotspot_y != sourceY) {
        std::cerr << "Hotspot mismatch against independent GetIconInfo read\n";
        return 1;
    }
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> converter;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    if (SUCCEEDED(hr)) hr = factory->CreateStream(&stream);
    if (SUCCEEDED(hr)) hr = stream->InitializeFromMemory(image.png.data(), static_cast<DWORD>(image.png.size()));
    if (SUCCEEDED(hr)) hr = factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder);
    if (SUCCEEDED(hr)) hr = decoder->GetFrame(0, &frame);
    if (SUCCEEDED(hr)) hr = factory->CreateFormatConverter(&converter);
    if (SUCCEEDED(hr)) hr = converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA,
        WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom);
    UINT width = 0, height = 0;
    if (SUCCEEDED(hr)) hr = converter->GetSize(&width, &height);
    std::vector<uint8_t> pixels(static_cast<size_t>(width) * height * 4u);
    if (SUCCEEDED(hr)) hr = converter->CopyPixels(nullptr, width * 4u, static_cast<UINT>(pixels.size()), pixels.data());
    if (FAILED(hr) || width != image.width || height != image.height || pixels.empty()) {
        std::cerr << "PNG round-trip decode or dimension check failed\n";
        return 1;
    }
    bool nonempty = false;
    for (size_t i = 3; i < pixels.size(); i += 4) nonempty |= pixels[i] != 0;
    if (!nonempty || image.png.size() > 60u * 1024u - 32u - 16u) {
        std::cerr << "PNG pixel or size check failed\n";
        return 1;
    }
    if (!CompareSourcePixels(cursor, width, height, pixels)) {
        std::cerr << "Decoded PNG pixels differ from independent system cursor bitmaps\n";
        return 1;
    }
    const std::filesystem::path requested(exportArrow ? argv[2] : argv[1]);
    const std::filesystem::path dir = exportArrow ? requested.parent_path() : requested;
    std::filesystem::create_directories(dir);
    const std::filesystem::path pngPath = exportArrow ? dir / L"system-arrow.png" : dir / L"current-system-cursor.png";
    std::ofstream png(pngPath, std::ios::binary);
    png.write(reinterpret_cast<const char*>(image.png.data()), static_cast<std::streamsize>(image.png.size()));
    png.close();
    std::wofstream meta(dir / (exportArrow ? L"system-arrow.json" : L"current-system-cursor.json"));
    meta << L"{\n  \"source\": \"" << (exportArrow ? L"LoadCursorW(IDC_ARROW) HCURSOR" : L"GetCursorInfo current visible HCURSOR") << L"\",\n"
         << L"  \"width\": " << image.width << L",\n  \"height\": " << image.height << L",\n"
         << L"  \"hotspot_x\": " << image.hotspot_x << L",\n  \"hotspot_y\": " << image.hotspot_y << L",\n"
         << L"  \"hotspot_matches_independent_GetIconInfo\": true,\n"
         << L"  \"png_bytes\": " << image.png.size() << L",\n"
         << L"  \"decoded_rgba_bytes\": " << pixels.size() << L",\n"
         << L"  \"visible_alpha_pixels\": " << nonempty << L"\n}\n";
    if (exportArrow) {
        HostCursorImageHeader header{};
        header.image_id = 1; header.width = image.width; header.height = image.height;
        header.hotspot_x = image.hotspot_x; header.hotspot_y = image.hotspot_y;
        header.desktop_width = 1920; header.desktop_height = 1080;
        std::ofstream payload(requested, std::ios::binary);
        payload.write(reinterpret_cast<const char*>(&header), sizeof(header));
        payload.write(reinterpret_cast<const char*>(image.png.data()), static_cast<std::streamsize>(image.png.size()));
        if (!payload) { std::cerr << "Failed writing image payload\n"; return 1; }
    }
    if (!png || !meta) { std::cerr << "Failed writing extraction artifacts\n"; return 1; }
    std::wcout << L"Saved " << pngPath.wstring() << L" size=" << width << L"x" << height
               << L" hotspot=" << image.hotspot_x << L"," << image.hotspot_y << L" png=" << image.png.size() << L" bytes\n";
    return 0;
}

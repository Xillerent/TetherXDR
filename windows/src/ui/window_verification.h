#pragma once
#include <objidl.h>
#include <gdiplus.h>
#include <filesystem>
#include <fstream>
#pragma comment(lib,"gdiplus.lib")
namespace tetherxdr {
// Explicit local smoke test. Only the window created by this host is captured.
inline bool SaveVerificationWindow(HWND window) {
    RECT rect{};
    if(!GetWindowRect(window,&rect)) return false;
    const int w=rect.right-rect.left,h=rect.bottom-rect.top;
    auto dc=GetWindowDC(window); if(!dc) return false;
    auto memory=CreateCompatibleDC(dc);
    auto bmp=CreateCompatibleBitmap(dc,w,h);
    auto old=SelectObject(memory,bmp);
    const bool printed=PrintWindow(window,memory,PW_RENDERFULLCONTENT);
    SelectObject(memory,old);
    Gdiplus::GdiplusStartupInput config;
    ULONG_PTR session=0; bool ok=false;
    if(printed && Gdiplus::GdiplusStartup(&session,&config,nullptr)==Gdiplus::Ok){
        {
            Gdiplus::Bitmap image(bmp,nullptr);
            CLSID png={0x557cf406,0x1a04,0x11d3,{0x9a,0x73,0,0,0xf8,0x1e,0xf3,0x2e}};
            ok=image.Save(L"usb-files-window.png",&png,nullptr)==Gdiplus::Ok;
        }
        Gdiplus::GdiplusShutdown(session);
    }
    DeleteObject(bmp); DeleteDC(memory); ReleaseDC(window,dc);
    return ok;
}
}

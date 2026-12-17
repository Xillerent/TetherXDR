#pragma once
#include <memory>
#include <string>
#include <windows.h>
namespace tetherxdr {
class UsbFiles {
    struct State;
    std::unique_ptr<State> state_;
public:
    UsbFiles();
    ~UsbFiles();
    void Command(HWND owner, const std::wstring& json);
    std::wstring Status(bool force = false);
    void SetStreaming(bool connected, bool headroom);
    void ClearCache();
};
}

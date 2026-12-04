#pragma once

#include <windows.h>
#include <cstdint>
#include <mutex>
#include <span>
#include <vector>

namespace tetherxdr {

// Injects snapshots of USB HID Keyboard/Keypad page usages as ordinary
// Windows keyboard input. SetPressedKeys accepts a complete ordered snapshot.
class VirtualKeyboard {
public:
    struct Key { uint8_t usage; WORD scan; bool extended; WORD specialVk; };
    VirtualKeyboard() = default;
    VirtualKeyboard(const VirtualKeyboard&) = delete;
    VirtualKeyboard& operator=(const VirtualKeyboard&) = delete;

    // False means invalid input or a partial Windows injection failure. In the
    // latter case the accepted target is retried by Tick() and actual state is
    // retained precisely for the events Windows accepted.
    bool SetPressedKeys(std::span<const uint8_t> usages);
    bool SendText(std::span<const uint8_t> utf8);
    void Tick();
    void ReleaseAll();

private:
    bool Send(const Key& key, bool up);
    void Reconcile();
    void UpdateRepeatConfiguration();
    void UpdateRepeatKey();
    bool IsHeld(uint8_t usage) const;

    mutable std::mutex mutex_;
    std::vector<uint8_t> desired_;
    std::vector<uint8_t> actual_;
    std::vector<uint8_t> borrowed_;
    uint8_t repeat_usage_ = 0;
    ULONGLONG repeat_started_ms_ = 0;
    ULONGLONG repeat_next_ms_ = 0;
    DWORD repeat_delay_ms_ = 500;
    DWORD repeat_period_ms_ = 33;
    bool repeat_config_loaded_ = false;
};

} // namespace tetherxdr

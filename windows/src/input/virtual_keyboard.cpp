#include "virtual_keyboard.h"
#include "tetherxdr_protocol.h"

#include <algorithm>
#include <array>
#include <unordered_set>

namespace tetherxdr {
namespace {
using Key = VirtualKeyboard::Key;

// Scan codes are set-1 physical positions. The table covers the 87 keys of a
// conventional US ANSI TKL (including Menu); keypad usages are intentionally
// absent. Right-side modifiers and navigation keys carry E0.
constexpr std::array<Key, 87> kKeys = {{
    {0x04,0x1e,false,0}, {0x05,0x30,false,0}, {0x06,0x2e,false,0}, {0x07,0x20,false,0},
    {0x08,0x12,false,0}, {0x09,0x21,false,0}, {0x0a,0x22,false,0}, {0x0b,0x23,false,0},
    {0x0c,0x17,false,0}, {0x0d,0x24,false,0}, {0x0e,0x25,false,0}, {0x0f,0x26,false,0},
    {0x10,0x32,false,0}, {0x11,0x31,false,0}, {0x12,0x18,false,0}, {0x13,0x19,false,0},
    {0x14,0x10,false,0}, {0x15,0x13,false,0}, {0x16,0x1f,false,0}, {0x17,0x14,false,0},
    {0x18,0x16,false,0}, {0x19,0x2f,false,0}, {0x1a,0x11,false,0}, {0x1b,0x2d,false,0},
    {0x1c,0x15,false,0}, {0x1d,0x2c,false,0},
    {0x1e,0x02,false,0}, {0x1f,0x03,false,0}, {0x20,0x04,false,0}, {0x21,0x05,false,0},
    {0x22,0x06,false,0}, {0x23,0x07,false,0}, {0x24,0x08,false,0}, {0x25,0x09,false,0},
    {0x26,0x0a,false,0}, {0x27,0x0b,false,0},
    {0x28,0x1c,false,0}, {0x29,0x01,false,0}, {0x2a,0x0e,false,0}, {0x2b,0x0f,false,0},
    {0x2c,0x39,false,0},
    {0x2d,0x0c,false,0}, {0x2e,0x0d,false,0}, {0x2f,0x1a,false,0}, {0x30,0x1b,false,0},
    {0x31,0x2b,false,0}, {0x33,0x27,false,0}, {0x34,0x28,false,0},
    {0x35,0x29,false,0}, {0x36,0x33,false,0}, {0x37,0x34,false,0}, {0x38,0x35,false,0},
    {0x39,0x3a,false,0},
    {0x3a,0x3b,false,0}, {0x3b,0x3c,false,0}, {0x3c,0x3d,false,0}, {0x3d,0x3e,false,0},
    {0x3e,0x3f,false,0}, {0x3f,0x40,false,0}, {0x40,0x41,false,0}, {0x41,0x42,false,0},
    {0x42,0x43,false,0}, {0x43,0x44,false,0}, {0x44,0x57,false,0}, {0x45,0x58,false,0},
    {0x46,0x37,true,0}, {0x47,0x46,false,0}, {0x48,0x45,false,VK_PAUSE},
    {0x49,0x52,true,0}, {0x4a,0x47,true,0}, {0x4b,0x49,true,0}, {0x4c,0x53,true,0},
    {0x4d,0x4f,true,0}, {0x4e,0x51,true,0}, {0x4f,0x4d,true,0}, {0x50,0x4b,true,0},
    {0x51,0x50,true,0}, {0x52,0x48,true,0},
    {0xe0,0x1d,false,0}, {0xe1,0x2a,false,0}, {0xe2,0x38,false,0},
    {0xe3,0x5b,true,0}, {0xe4,0x1d,true,0}, {0xe5,0x36,false,0}, {0xe6,0x38,true,0},
    {0xe7,0x5c,true,0}, {0x65,0x5d,true,0}
}};

const Key* Find(uint8_t usage) {
    const auto it = std::find_if(kKeys.begin(), kKeys.end(), [=](const Key& k) { return k.usage == usage; });
    return it == kKeys.end() ? nullptr : &*it;
}
bool IsModifier(uint8_t u) { return u >= 0xe0 && u <= 0xe7; }
bool IsToggle(uint8_t u) { return u == 0x39 || u == 0x47 || u == 0x53; }
bool IsRepeatable(uint8_t u) { return !IsModifier(u) && !IsToggle(u) && u != 0x48; }
int ModifierVk(uint8_t u) {
    switch (u) {
    case 0xe0: return VK_LCONTROL; case 0xe1: return VK_LSHIFT; case 0xe2: return VK_LMENU;
    case 0xe3: return VK_LWIN; case 0xe4: return VK_RCONTROL; case 0xe5: return VK_RSHIFT;
    case 0xe6: return VK_RMENU; case 0xe7: return VK_RWIN; default: return u == 0x65 ? VK_APPS : 0;
    }
}
}

bool VirtualKeyboard::SetPressedKeys(std::span<const uint8_t> usages) {
    std::lock_guard lock(mutex_);
    std::unordered_set<uint8_t> unique;
    for (uint8_t u : usages) if (!Find(u) || !unique.insert(u).second) return false;
    desired_.assign(usages.begin(), usages.end());
    UpdateRepeatKey();
    Reconcile();
    return actual_.size() == desired_.size() &&
        std::all_of(desired_.begin(), desired_.end(), [this](uint8_t u) { return IsHeld(u); });
}

bool VirtualKeyboard::SendText(std::span<const uint8_t> utf8) {
    if (utf8.empty() || utf8.size() > kMaxInputTextBytes ||
        std::find(utf8.begin(), utf8.end(), 0) != utf8.end()) return false;

    const auto* bytes = reinterpret_cast<const char*>(utf8.data());
    const auto byteCount = static_cast<int>(utf8.size());
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes, byteCount, nullptr, 0);
    if (count <= 0) return false;
    std::vector<wchar_t> text(count);
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes, byteCount, text.data(), count) != count)
        return false;

    std::vector<INPUT> events;
    events.reserve(text.size() * 2);
    for (const wchar_t unit : text) {
        INPUT event{};
        event.type = INPUT_KEYBOARD;
        event.ki.wScan = unit;
        event.ki.dwFlags = KEYEVENTF_UNICODE;
        events.push_back(event);
        event.ki.dwFlags |= KEYEVENTF_KEYUP;
        events.push_back(event);
    }

    std::lock_guard lock(mutex_);
    const auto sent = SendInput(static_cast<UINT>(events.size()), events.data(), sizeof(INPUT));
    if ((sent & 1u) != 0) SendInput(1, &events[sent], sizeof(INPUT));
    return sent == events.size();
}

void VirtualKeyboard::Tick() {
    std::lock_guard lock(mutex_);
    // A borrowed modifier may become free while the virtual hold is ongoing.
    // Re-inject at that point so the requested chord remains held.
    for (auto it = borrowed_.begin(); it != borrowed_.end();) {
        if (std::find(desired_.begin(), desired_.end(), *it) == desired_.end()) { ++it; continue; }
        const int vk = ModifierVk(*it);
        if (!vk || (GetAsyncKeyState(vk) & 0x8000)) { ++it; continue; }
        if (!Send(*Find(*it), false)) { ++it; continue; }
        it = borrowed_.erase(it);
    }
    Reconcile();
    if (!repeat_usage_ || !IsHeld(repeat_usage_)) return;
    UpdateRepeatConfiguration();
    const ULONGLONG now = GetTickCount64();
    if (now < repeat_next_ms_) return;
    const Key* key = Find(repeat_usage_);
    if (!key) return;
    INPUT input{};
    input.type = INPUT_KEYBOARD;
    input.ki.wVk = key->specialVk;
    input.ki.wScan = key->specialVk ? 0 : key->scan;
    input.ki.dwFlags = key->specialVk ? 0 : KEYEVENTF_SCANCODE | (key->extended ? KEYEVENTF_EXTENDEDKEY : 0);
    if (SendInput(1, &input, sizeof(INPUT)) == 1) repeat_next_ms_ = now + repeat_period_ms_;
}

void VirtualKeyboard::ReleaseAll() {
    std::lock_guard lock(mutex_);
    desired_.clear();
    UpdateRepeatKey();
    Reconcile();
}

bool VirtualKeyboard::Send(const Key& key, bool up) {
    INPUT input{};
    input.type = INPUT_KEYBOARD;
    input.ki.wVk = key.specialVk;
    input.ki.wScan = key.specialVk ? 0 : key.scan;
    input.ki.dwFlags = key.specialVk ? 0 : KEYEVENTF_SCANCODE | (key.extended ? KEYEVENTF_EXTENDEDKEY : 0);
    if (up) input.ki.dwFlags |= KEYEVENTF_KEYUP;
    return SendInput(1, &input, sizeof(INPUT)) == 1;
}

void VirtualKeyboard::Reconcile() {
    // Release in reverse snapshot order, preserving modifiers until their
    // dependent keys have gone up. Commit each event only after SendInput.
    for (auto it = actual_.rbegin(); it != actual_.rend();) {
        const uint8_t u = *it;
        if (std::find(desired_.begin(), desired_.end(), u) != desired_.end()) { ++it; continue; }
        const Key* key = Find(u);
        if (std::find(borrowed_.begin(), borrowed_.end(), u) != borrowed_.end()) {
            borrowed_.erase(std::remove(borrowed_.begin(), borrowed_.end(), u), borrowed_.end());
            const auto eraseAt = std::next(it).base();
            it = std::vector<uint8_t>::reverse_iterator(actual_.erase(eraseAt));
            continue;
        }
        if (!Send(*key, true)) return;
        const auto eraseAt = std::next(it).base();
        it = std::vector<uint8_t>::reverse_iterator(actual_.erase(eraseAt));
    }
    for (uint8_t u : desired_) {
        if (IsHeld(u)) continue;
        const int modifierVk = ModifierVk(u);
        if (modifierVk && (GetAsyncKeyState(modifierVk) & 0x8000)) {
            borrowed_.push_back(u);
            actual_.push_back(u);
            continue;
        }
        if (!Send(*Find(u), false)) return;
        actual_.push_back(u);
    }
}

bool VirtualKeyboard::IsHeld(uint8_t usage) const {
    return std::find(actual_.begin(), actual_.end(), usage) != actual_.end();
}

void VirtualKeyboard::UpdateRepeatKey() {
    uint8_t next = 0;
    for (uint8_t u : desired_) if (IsRepeatable(u)) next = u;
    if (next == repeat_usage_) return;
    repeat_usage_ = next;
    // Fast taps never need a system repeat query. Keep the timings for a
    // typing burst and refresh after an idle interval rather than on each edge.
    const auto now = GetTickCount64();
    if (now - repeat_started_ms_ >= 2000) repeat_config_loaded_ = false;
    repeat_started_ms_ = now;
    if (!next) return;
    UpdateRepeatConfiguration();
    repeat_next_ms_ = repeat_started_ms_ + repeat_delay_ms_;
}

void VirtualKeyboard::UpdateRepeatConfiguration() {
    if (repeat_config_loaded_) return;
    repeat_config_loaded_ = true;
    int delay = 1, speed = 31;
    if (SystemParametersInfoW(SPI_GETKEYBOARDDELAY, 0, &delay, 0))
        repeat_delay_ms_ = static_cast<DWORD>((std::clamp(delay, 0, 3) + 1) * 250);
    if (SystemParametersInfoW(SPI_GETKEYBOARDSPEED, 0, &speed, 0)) {
        const double hz = 2.5 + (std::clamp(speed, 0, 31) / 31.0) * 27.5;
        repeat_period_ms_ = static_cast<DWORD>(1000.0 / hz + 0.5);
    }
}

} // namespace tetherxdr

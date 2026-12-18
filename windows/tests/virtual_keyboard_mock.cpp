// Isolated Win32 input mock; this test never sends keys to the desktop.
#include <windows.h>
#include <array>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstdint>
#include <iostream>
#include <vector>

namespace vk_mock {
inline ULONGLONG now = 1000;
inline int delay = 1, speed = 31;
inline int failAfter = -1;
inline std::vector<INPUT> events;
inline ULONGLONG WINAPI Tick() { return now; }
inline BOOL WINAPI Spi(UINT action, UINT, PVOID output, UINT) {
    if (action == SPI_GETKEYBOARDDELAY) *static_cast<int*>(output) = delay;
    else if (action == SPI_GETKEYBOARDSPEED) *static_cast<int*>(output) = speed;
    return TRUE;
}
inline SHORT WINAPI KeyState(int) { return 0; }
inline UINT WINAPI Send(UINT count, LPINPUT inputs, int) {
    if (failAfter == 0) { failAfter = -1; return 0; }
    if (failAfter > 0) --failAfter;
    events.insert(events.end(), inputs, inputs + count);
    return count;
}
}
#define GetTickCount64 vk_mock::Tick
#define SystemParametersInfoW vk_mock::Spi
#define GetAsyncKeyState vk_mock::KeyState
#define SendInput vk_mock::Send
#include "../src/input/virtual_keyboard.cpp"

using tetherxdr::VirtualKeyboard;
struct Expected { uint8_t usage; WORD scan; bool extended; };
static constexpr Expected kExpected[] = {
 {4,0x1e,0},{5,0x30,0},{6,0x2e,0},{7,0x20,0},{8,0x12,0},{9,0x21,0},{10,0x22,0},{11,0x23,0},{12,0x17,0},{13,0x24,0},{14,0x25,0},{15,0x26,0},
 {16,0x32,0},{17,0x31,0},{18,0x18,0},{19,0x19,0},{20,0x10,0},{21,0x13,0},{22,0x1f,0},{23,0x14,0},{24,0x16,0},{25,0x2f,0},{26,0x11,0},{27,0x2d,0},{28,0x15,0},{29,0x2c,0},
 {30,2,0},{31,3,0},{32,4,0},{33,5,0},{34,6,0},{35,7,0},{36,8,0},{37,9,0},{38,10,0},{39,11,0},
 {40,0x1c,0},{41,1,0},{42,0x0e,0},{43,0x0f,0},{44,0x39,0},
 {45,0x0c,0},{46,0x0d,0},{47,0x1a,0},{48,0x1b,0},{49,0x2b,0},{51,0x27,0},{52,0x28,0},{53,0x29,0},{54,0x33,0},{55,0x34,0},{56,0x35,0},
 {57,0x3a,0},{58,0x3b,0},{59,0x3c,0},{60,0x3d,0},{61,0x3e,0},{62,0x3f,0},{63,0x40,0},{64,0x41,0},{65,0x42,0},{66,0x43,0},{67,0x44,0},{68,0x57,0},{69,0x58,0},
 {70,0x37,1},{71,0x46,0},{72,0x45,0},{73,0x52,1},{74,0x47,1},{75,0x49,1},{76,0x53,1},{77,0x4f,1},{78,0x51,1},{79,0x4d,1},{80,0x4b,1},{81,0x50,1},{82,0x48,1},
 {0xe0,0x1d,0},{0xe1,0x2a,0},{0xe2,0x38,0},{0xe3,0x5b,1},{0xe4,0x1d,1},{0xe5,0x36,0},{0xe6,0x38,1},{0xe7,0x5c,1},{0x65,0x5d,1}
};

int main() {
    static_assert(std::size(kExpected) == 87);
    VirtualKeyboard keyboard;
    std::array<uint8_t, 87> all{};
    for (size_t i=0;i<all.size();++i) all[i]=kExpected[i].usage;
    assert(keyboard.SetPressedKeys(all));
    assert(vk_mock::events.size() == 87);
    for (size_t i=0;i<all.size();++i) {
        const auto& e=vk_mock::events[i];
        assert(e.type==INPUT_KEYBOARD);
        if (kExpected[i].usage==0x48) {
            assert(e.ki.wVk==VK_PAUSE && e.ki.wScan==0 && e.ki.dwFlags==0);
        } else {
            assert(e.ki.wVk==0 && e.ki.wScan==kExpected[i].scan);
            assert(((e.ki.dwFlags & KEYEVENTF_EXTENDEDKEY)!=0) == kExpected[i].extended);
        }
        assert(!(e.ki.dwFlags & KEYEVENTF_KEYUP));
    }
    keyboard.ReleaseAll();
    assert(vk_mock::events.size()==174);
    for (size_t i=0;i<87;++i) assert(vk_mock::events[87+i].ki.dwFlags & KEYEVENTF_KEYUP);

    vk_mock::events.clear();
    const uint8_t chord[]{0xe0,0x06}; // left Ctrl + C
    assert(keyboard.SetPressedKeys(chord));
    const uint8_t shared[]{0xe0,0x06,0x07}; // keep Ctrl/C, add D
    assert(keyboard.SetPressedKeys(shared) && vk_mock::events.size()==3);
    const uint8_t invalid[]{0xe0,0xe0};
    assert(!keyboard.SetPressedKeys(invalid) && vk_mock::events.size()==3);
    const uint8_t ctrlOnly[]{0xe0};
    assert(keyboard.SetPressedKeys(ctrlOnly) && vk_mock::events.size()==5);
    assert(vk_mock::events[3].ki.wScan==0x20 && (vk_mock::events[3].ki.dwFlags&KEYEVENTF_KEYUP));
    assert(vk_mock::events[4].ki.wScan==0x2e && (vk_mock::events[4].ki.dwFlags&KEYEVENTF_KEYUP));

    keyboard.ReleaseAll();
    vk_mock::events.clear();
    const uint8_t held[]{0x04};
    assert(keyboard.SetPressedKeys(held));
    vk_mock::now += 499; keyboard.Tick(); assert(vk_mock::events.size()==1);
    vk_mock::now += 1; keyboard.Tick(); assert(vk_mock::events.size()==2);
    vk_mock::now += 32; keyboard.Tick(); assert(vk_mock::events.size()==2);
    vk_mock::now += 1; keyboard.Tick(); assert(vk_mock::events.size()==3);
    keyboard.ReleaseAll();
    vk_mock::now += 1000; keyboard.Tick(); assert(vk_mock::events.size()==4);

    vk_mock::events.clear();
    vk_mock::failAfter=1;
    const uint8_t two[]{0xe0,0x06};
    assert(!keyboard.SetPressedKeys(two)); // Ctrl accepted, C failed
    assert(vk_mock::events.size()==1);
    keyboard.Tick(); assert(vk_mock::events.size()==2 && vk_mock::events[1].ki.wScan==0x2e);
    vk_mock::failAfter=0;
    keyboard.ReleaseAll(); // failed up remains pending
    assert(vk_mock::events.size()==2);
    keyboard.Tick(); assert(vk_mock::events.size()==4);

    vk_mock::events.clear();
    const uint8_t utf8[]{0x41, 0xe4, 0xbd, 0xa0, 0xf0, 0x9f, 0x8e, 0xa8}; // A, U+4F60, U+1F3A8
    const WORD utf16[]{0x0041, 0x4f60, 0xd83c, 0xdfa8};
    assert(keyboard.SendText(utf8));
    assert(vk_mock::events.size() == 8);
    for (size_t i = 0; i < std::size(utf16); ++i) {
        const auto& down = vk_mock::events[i * 2].ki;
        const auto& up = vk_mock::events[i * 2 + 1].ki;
        assert(down.wVk == 0 && down.wScan == utf16[i] && down.dwFlags == KEYEVENTF_UNICODE);
        assert(up.wVk == 0 && up.wScan == utf16[i] && up.dwFlags == (KEYEVENTF_UNICODE | KEYEVENTF_KEYUP));
    }
    const uint8_t invalidUtf8[]{0xf0, 0x9f};
    assert(!keyboard.SendText(invalidUtf8));
    assert(vk_mock::events.size() == 8);

    // High-rate complete snapshots must reconcile without losing transitions.
    // This runs entirely through the mocked SendInput API.
    vk_mock::events.clear();
    for (int i = 0; i < 10000; ++i) {
        const uint8_t snapshot[]{static_cast<uint8_t>(4 + (i % 3))};
        assert(keyboard.SetPressedKeys(snapshot));
    }
    const uint8_t finalKey[]{6};
    assert(keyboard.SetPressedKeys(finalKey));
    keyboard.ReleaseAll();
    assert(vk_mock::events.size() == 20002);
    assert((vk_mock::events.front().ki.dwFlags & KEYEVENTF_KEYUP) == 0);
    assert((vk_mock::events.back().ki.dwFlags & KEYEVENTF_KEYUP) != 0);
    vk_mock::events.clear();
    for (int i = 0; i < 5000; ++i) {
        assert(keyboard.SetPressedKeys(held));
        assert(keyboard.SetPressedKeys({}));
        const auto& press = vk_mock::events.at(i * 2).ki;
        const auto& release = vk_mock::events.at(i * 2 + 1).ki;
        assert(press.wScan == 0x1e && !(press.dwFlags & KEYEVENTF_KEYUP));
        assert(release.wScan == 0x1e && (release.dwFlags & KEYEVENTF_KEYUP));
    }
    assert(vk_mock::events.size() == 10000);
    std::cout << "virtual_keyboard_mock passed\n";
}

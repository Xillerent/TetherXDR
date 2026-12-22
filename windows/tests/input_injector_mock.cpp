// Isolated dynamic test for the production InputInjector implementation.
// Every Windows pointer creation/injection API call is replaced locally; this
// test never creates OS pointer devices, moves the cursor, or sends keys.
#include <windows.h>
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

#include "input/input_injector.h"

namespace mock {
struct Call { HSYNTHETICPOINTERDEVICE device; std::vector<POINTER_TYPE_INFO> points; };
inline std::vector<Call> calls;
inline int created = 0;
inline bool failNextInject = false;
inline ULONGLONG now = 10000;
inline int virtualScreenX = 0;
inline int virtualScreenY = 0;
inline HWND foregroundWindow = nullptr;
inline HWND hitWindowOverride = nullptr;
inline bool overrideHitWindow = false;
inline bool windowsCtrlDown = false;
inline bool physicalMouseLeftDown = false;
inline bool injectedMouseLeftDown = false;
inline bool failNextMouseUp = false;
inline std::vector<std::vector<INPUT>> inputCalls;
inline int clientWidth = 2420;
inline POINT systemCursor{500, 500};
inline int cursorSetCalls = 0;
inline int injectedControlDowns = 0;
inline int injectedControlUps = 0;
inline HSYNTHETICPOINTERDEVICE WINAPI Create(POINTER_INPUT_TYPE type, ULONG, POINTER_FEEDBACK_MODE) {
    ++created;
    return reinterpret_cast<HSYNTHETICPOINTERDEVICE>(static_cast<uintptr_t>(type) * 100 + created);
}
inline BOOL WINAPI Destroy(HSYNTHETICPOINTERDEVICE) { return TRUE; }
inline BOOL WINAPI Inject(HSYNTHETICPOINTERDEVICE device, const POINTER_TYPE_INFO* points, UINT32 count) {
    if (failNextInject) { failNextInject = false; SetLastError(ERROR_ACCESS_DENIED); return FALSE; }
    Call c{device, {}};
    c.points.assign(points, points + count);
    calls.push_back(std::move(c));
    return TRUE;
}
inline ULONGLONG WINAPI Tick() { return now; }
inline int WINAPI SystemMetric(int metric) {
    if (metric == SM_XVIRTUALSCREEN) return virtualScreenX;
    if (metric == SM_YVIRTUALSCREEN) return virtualScreenY;
    if (metric == SM_CXVIRTUALSCREEN) return 4840;
    if (metric == SM_CYVIRTUALSCREEN) return 1668;
    assert(false && "unexpected system metric query");
    return 0;
}
inline BOOL WINAPI GetCursor(LPPOINT point) { *point = systemCursor; return TRUE; }
inline BOOL WINAPI Cursor(LONG x, LONG y) { ++cursorSetCalls; systemCursor = POINT{x, y}; return TRUE; }
inline UINT WINAPI Send(UINT count, LPINPUT inputs, int) {
    if (failNextMouseUp) {
        for (UINT i = 0; i < count; ++i) {
            if (inputs[i].type == INPUT_MOUSE && (inputs[i].mi.dwFlags & MOUSEEVENTF_LEFTUP)) {
                failNextMouseUp = false;
                SetLastError(ERROR_ACCESS_DENIED);
                return 0;
            }
        }
    }
    inputCalls.emplace_back(inputs, inputs + count);
    for (UINT i = 0; i < count; ++i) {
        const auto& input = inputs[i];
        if (input.type == INPUT_KEYBOARD && (input.ki.wVk == VK_LCONTROL || input.ki.wVk == VK_CONTROL)) {
            if (input.ki.dwFlags & KEYEVENTF_KEYUP) { windowsCtrlDown = false; ++injectedControlUps; }
            else { windowsCtrlDown = true; ++injectedControlDowns; }
        } else if (input.type == INPUT_MOUSE) {
            if (input.mi.dwFlags & MOUSEEVENTF_LEFTDOWN) injectedMouseLeftDown = true;
            if (input.mi.dwFlags & MOUSEEVENTF_LEFTUP) injectedMouseLeftDown = false;
        }
    }
    return count;
}
inline HWND WINAPI Foreground() { return foregroundWindow; }
inline HWND WINAPI WindowAtPoint(POINT) { return overrideHitWindow ? hitWindowOverride : foregroundWindow; }
inline HWND WINAPI RootWindow(HWND window, UINT) { return window; }
inline DWORD WINAPI WindowProcessId(HWND window, DWORD* processId) {
    if (window != foregroundWindow && window != reinterpret_cast<HWND>(123)) return 0;
    *processId = 1234;
    return 1;
}
inline HANDLE WINAPI Open(DWORD, BOOL, DWORD) { return reinterpret_cast<HANDLE>(1234); }
inline BOOL WINAPI QueryImage(HANDLE, DWORD, LPWSTR path, DWORD* pathLength) {
    constexpr wchar_t image[] = L"C:\\Program Files\\Maxon\\ZBrush\\ZBrush.exe";
    constexpr DWORD required = static_cast<DWORD>(_countof(image) - 1);
    if (*pathLength < required) return FALSE;
    std::copy(image, image + required, path);
    *pathLength = required;
    return TRUE;
}
inline BOOL WINAPI Close(HANDLE) { return TRUE; }
inline SHORT WINAPI AsyncKeyState(int key) {
    if ((key == VK_CONTROL && windowsCtrlDown) || (key == VK_LBUTTON && physicalMouseLeftDown)) return static_cast<SHORT>(0x8000);
    return 0;
}
inline BOOL WINAPI ClientRect(HWND, LPRECT rect) { *rect = RECT{0, 0, clientWidth, 1668}; return TRUE; }
inline BOOL WINAPI ClientPoint(HWND, LPPOINT point) { point->x -= -2420; return TRUE; }
}

#define CreateSyntheticPointerDevice mock::Create
#define DestroySyntheticPointerDevice mock::Destroy
#define InjectSyntheticPointerInput mock::Inject
#define GetTickCount64 mock::Tick
#define GetSystemMetrics mock::SystemMetric
#define GetForegroundWindow mock::Foreground
#define WindowFromPoint mock::WindowAtPoint
#define GetAncestor mock::RootWindow
#define GetWindowThreadProcessId mock::WindowProcessId
#define OpenProcess mock::Open
#define QueryFullProcessImageNameW mock::QueryImage
#define CloseHandle mock::Close
#define GetAsyncKeyState mock::AsyncKeyState
inline BOOL WINAPI MockCursorInfo(PCURSORINFO ci) { ci->flags = CURSOR_SHOWING; return TRUE; }
#define GetCursorInfo MockCursorInfo
#define GetCursorPos mock::GetCursor
#define GetClientRect mock::ClientRect
#define ScreenToClient mock::ClientPoint
#define SetCursorPos mock::Cursor
#define SendInput mock::Send
#include "../src/input/input_injector.cpp"

using namespace tetherxdr;

static void check(bool ok, const char* message) {
    if (!ok) { std::cerr << "FAIL: " << message << '\n'; std::exit(1); }
}

int main() {
    check(DecodePenPressureStrengthPercent(0) == 100 &&
          DecodePenPressureStrengthPercent(100u << kPenPressureStrengthShift) == 100 &&
          DecodePenPressureStrengthPercent(49u << kPenPressureStrengthShift) == 100 &&
          DecodePenPressureStrengthPercent(301u << kPenPressureStrengthShift) == 100 &&
          DecodePenPressureStrengthPercent(50u << kPenPressureStrengthShift) == 50 &&
          DecodePenPressureStrengthPercent(300u << kPenPressureStrengthShift) == 300,
          "pressure strength decoder defaults zero, 100, and out-of-range; accepts 50..300");
    check(DecodePenGlobalPressureStrengthPercent(0) == 100 &&
          DecodePenGlobalPressureStrengthPercent(100u << kPenGlobalPressureStrengthShift) == 100 &&
          DecodePenGlobalPressureStrengthPercent(50u << kPenGlobalPressureStrengthShift) == 50 &&
          DecodePenGlobalPressureStrengthPercent(300u << kPenGlobalPressureStrengthShift) == 300,
          "global pressure decoder defaults to nominal and accepts 50..300");
    InputInjector injector;
    check(injector.Initialize(), "mock pointer devices initialize");
    check(mock::created == 2 && injector.IsPenDeviceReady() && injector.IsTouchDeviceReady(), "PT_PEN and PT_TOUCH devices");
    injector.SetTargetMonitorRect(RECT{100, 200, 1100, 1000});

    // Exercise the WebRTC mouse payload against a SendInput mock. This verifies
    // coordinate mapping, button transitions, invalid-input rejection, and
    // lifecycle release without moving the real system cursor.
    MouseEventPayload mouse{.25f, .75f, 1};
    auto mouseCalls = mock::inputCalls.size();
    injector.InjectMouseEvent(mouse);
    check(mock::inputCalls.size() == mouseCalls + 1 && mock::inputCalls.back().size() == 2,
          "mouse down sends absolute move and button transition together");
    const auto& firstMouseDown = mock::inputCalls.back();
    check(firstMouseDown[0].type == INPUT_MOUSE &&
          (firstMouseDown[0].mi.dwFlags & (MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK)) ==
              (MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK) &&
          firstMouseDown[0].mi.dx == MulDiv(350, 65535, 4839) &&
          firstMouseDown[0].mi.dy == MulDiv(799, 65535, 1667) &&
          firstMouseDown[1].mi.dwFlags == MOUSEEVENTF_LEFTDOWN,
          "mouse event maps target monitor coordinates and presses left button");
    mouse.x = .5f; mouse.y = .5f;
    mouseCalls = mock::inputCalls.size();
    injector.InjectMouseEvent(mouse);
    check(mock::inputCalls.size() == mouseCalls + 1 && mock::inputCalls.back().size() == 1 &&
          (mock::inputCalls.back()[0].mi.dwFlags & MOUSEEVENTF_MOVE) != 0,
          "held mouse movement sends no duplicate button transition");
    mouseCalls = mock::inputCalls.size();
    check(injector.InjectMouseRelative({18, -11}) && mock::inputCalls.size() == mouseCalls + 1 &&
          mock::inputCalls.back().size() == 1 && mock::inputCalls.back()[0].type == INPUT_MOUSE &&
          mock::inputCalls.back()[0].mi.dwFlags == MOUSEEVENTF_MOVE &&
          mock::inputCalls.back()[0].mi.dx == 18 && mock::inputCalls.back()[0].mi.dy == -11 &&
          mock::injectedMouseLeftDown,
          "relative drag sends signed movement without repositioning or changing held buttons");
    mouseCalls = mock::inputCalls.size();
    check(injector.InjectMouseWheel({120}) && mock::inputCalls.size() == mouseCalls + 1 &&
          mock::inputCalls.back().size() == 1 && mock::inputCalls.back()[0].mi.dwFlags == MOUSEEVENTF_WHEEL &&
          mock::inputCalls.back()[0].mi.mouseData == 120,
          "mouse wheel sends signed 120-unit notch without pointer positioning");
    mouseCalls = mock::inputCalls.size();
    check(injector.InjectMouseWheel({-120}) && mock::inputCalls.size() == mouseCalls + 1 &&
          mock::inputCalls.back().size() == 1 && mock::inputCalls.back()[0].type == INPUT_MOUSE &&
          mock::inputCalls.back()[0].mi.dwFlags == MOUSEEVENTF_WHEEL &&
          mock::inputCalls.back()[0].mi.mouseData == static_cast<DWORD>(-120),
          "negative mouse wheel preserves signed delta");
    mouseCalls = mock::inputCalls.size();
    check(!injector.InjectMouseWheel({0}) && mock::inputCalls.size() == mouseCalls,
          "zero mouse wheel does not inject input");
    check(!injector.InjectMouseRelative({0, 0}) && mock::inputCalls.size() == mouseCalls,
          "stationary relative samples do not inject input");
    mouse.buttons = 3;
    injector.InjectMouseEvent(mouse);
    check(mock::inputCalls.back().size() == 2 &&
          mock::inputCalls.back()[1].mi.dwFlags == MOUSEEVENTF_RIGHTDOWN,
          "mouse button snapshot emits only the newly pressed right button");
    mouse.x = std::numeric_limits<float>::quiet_NaN();
    mouseCalls = mock::inputCalls.size();
    injector.InjectMouseEvent(mouse);
    check(mock::inputCalls.size() == mouseCalls, "invalid mouse coordinates are ignored");
    mouse.x = .5f; mouse.buttons = 32;
    injector.InjectMouseEvent(mouse);
    check(mock::inputCalls.size() == mouseCalls, "invalid mouse button mask is ignored");
    mouse.buttons = 1;
    injector.InjectMouseEvent(mouse);
    check(mock::inputCalls.back().size() == 2 &&
          mock::inputCalls.back()[1].mi.dwFlags == MOUSEEVENTF_RIGHTUP,
          "button snapshot emits right release while preserving left hold");
    injector.ResetActivePointers();
    check(!mock::injectedMouseLeftDown && mock::inputCalls.back().size() == 1 &&
          mock::inputCalls.back()[0].mi.dwFlags == MOUSEEVENTF_LEFTUP,
          "input reset releases the final held mouse button");
    mouseCalls = mock::inputCalls.size();
    injector.InjectMouseButtons(1);
    mock::failNextMouseUp = true;
    injector.ResetActivePointers();
    check(mock::injectedMouseLeftDown, "failed reset retains the held button");
    injector.ValidateActiveInputTarget();
    check(!mock::injectedMouseLeftDown, "periodic validation retries a failed reset without peer input");
    injector.InjectMouseButtons(1);
    mock::failNextMouseUp = true;
    injector.InjectMouseButtons(0);
    check(mock::injectedMouseLeftDown, "failed peer release retains the held button");
    injector.ValidateActiveInputTarget();
    check(!mock::injectedMouseLeftDown, "periodic validation retries a failed peer release");
    mouseCalls = mock::inputCalls.size();
    injector.InjectMouseButtons(5);
    check(mock::inputCalls.size() == mouseCalls + 1 && mock::inputCalls.back().size() == 1 &&
          mock::inputCalls.back()[0].mi.dwFlags == (MOUSEEVENTF_LEFTDOWN | MOUSEEVENTF_MIDDLEDOWN) &&
          (mock::inputCalls.back()[0].mi.dwFlags & MOUSEEVENTF_MOVE) == 0,
          "button-only mouse snapshot presses left and middle without moving the cursor");
    injector.InjectMouseButtons(0);
    check(mock::inputCalls.back().size() == 1 &&
          mock::inputCalls.back()[0].mi.dwFlags == (MOUSEEVENTF_LEFTUP | MOUSEEVENTF_MIDDLEUP),
          "button-only mouse snapshot releases every held button without moving the cursor");
    injector.InjectMouseButtons(8 | 16);
    check(mock::inputCalls.back().size() == 2 &&
          mock::inputCalls.back()[0].mi.dwFlags == MOUSEEVENTF_XDOWN && mock::inputCalls.back()[0].mi.mouseData == XBUTTON1 &&
          mock::inputCalls.back()[1].mi.dwFlags == MOUSEEVENTF_XDOWN && mock::inputCalls.back()[1].mi.mouseData == XBUTTON2,
          "X1 and X2 are distinct side-button events without movement");
    injector.InjectMouseButtons(4 | 16);
    check(mock::inputCalls.back().size() == 2 &&
          mock::inputCalls.back()[0].mi.dwFlags == MOUSEEVENTF_MIDDLEDOWN &&
          mock::inputCalls.back()[1].mi.dwFlags == MOUSEEVENTF_XUP && mock::inputCalls.back()[1].mi.mouseData == XBUTTON1,
          "middle does not press left/right; held X2 is not pressed twice when releasing X1");
    injector.InjectMouseButtons(0);
    check(mock::inputCalls.back().size() == 2 &&
          mock::inputCalls.back()[0].mi.dwFlags == MOUSEEVENTF_MIDDLEUP &&
          mock::inputCalls.back()[1].mi.dwFlags == MOUSEEVENTF_XUP && mock::inputCalls.back()[1].mi.mouseData == XBUTTON2,
          "middle and remaining side button release independently");

    mock::systemCursor = POINT{500, 500};
    int cursorSetsBefore = mock::cursorSetCalls;
    check(injector.SetMouseMode(true) && mock::cursorSetCalls == cursorSetsBefore &&
          mock::systemCursor.x == 500 && mock::systemCursor.y == 500,
          "enabling mouse mode preserves a cursor already on the selected monitor");
    mouseCalls = mock::inputCalls.size();
    check(injector.InjectMouseRelative({900, -900}) && mock::systemCursor.x == 1099 &&
          mock::systemCursor.y == 200 && mock::inputCalls.size() == mouseCalls,
          "mouse mode clamps relative cursor travel to controlled monitor using system position APIs");
    check(injector.SetMouseMode(false), "mouse mode disables cleanly");
    mock::systemCursor = POINT{1500, 1500};
    cursorSetsBefore = mock::cursorSetCalls;
    check(injector.SetMouseMode(true) && mock::cursorSetCalls == cursorSetsBefore + 1 &&
          mock::systemCursor.x == 600 && mock::systemCursor.y == 600,
          "first enable centers the cursor only when it is outside the controlled monitor");
    injector.SetTargetMonitorRect(RECT{1000, 200, 2000, 1000});
    check(mock::systemCursor.x == 1000 && mock::systemCursor.y == 600,
          "active mouse mode clamps cursor onto a newly selected monitor");
    injector.SetTargetMonitorRect(RECT{-2420, -1668, 0, 0});
    check(injector.RecenterMouse() == 0 && mock::systemCursor.x == -1210 && mock::systemCursor.y == -834,
          "recenter targets the active negative-coordinate monitor");
    check(injector.InjectMouseRelative({50, 34}) && mock::systemCursor.x == -1160 && mock::systemCursor.y == -800,
          "relative movement still works after recenter");
    check(injector.SetMouseMode(false), "mouse mode can be disabled after centering");
    check(injector.RecenterMouse() == 1, "recenter is gated by mouse mode");
    injector.SetTargetMonitorRect(RECT{100, 200, 1100, 1000});

    PenEventPayload pen{};
    pen.norm_x = .25f; pen.norm_y = .75f; pen.pressure = .625f;
    pen.tilt_x_deg = -31; pen.tilt_y_deg = 47; pen.roll_deg = 725;
    pen.state = static_cast<uint16_t>(PenEventState::Down);
    injector.InjectPenEvent(pen);
    check(mock::calls.size() == 1 && mock::calls.back().points.size() == 1, "pen down emitted");
    auto p = mock::calls.back().points[0].penInfo;
    check(mock::calls.back().points[0].type == PT_PEN, "actual production path emits PT_PEN");
    check((p.pointerInfo.pointerFlags & (POINTER_FLAG_NEW | POINTER_FLAG_DOWN | POINTER_FLAG_INCONTACT | POINTER_FLAG_INRANGE)) ==
          (POINTER_FLAG_NEW | POINTER_FLAG_DOWN | POINTER_FLAG_INCONTACT | POINTER_FLAG_INRANGE), "first pen event DOWN/NEW");
    check(p.pointerInfo.ptPixelLocation.x == 350 && p.pointerInfo.ptPixelLocation.y == 799, "pen normalized coordinate mapping");
    check((p.penMask & (PEN_MASK_PRESSURE | PEN_MASK_TILT_X | PEN_MASK_TILT_Y | PEN_MASK_ROTATION)) ==
          (PEN_MASK_PRESSURE | PEN_MASK_TILT_X | PEN_MASK_TILT_Y | PEN_MASK_ROTATION), "pressure/tilt/rotation masks");
    check(p.pressure == 640 && p.tiltX == -31 && p.tiltY == 47 && p.rotation == 5, "pressure/tilt/rotation values");
    const auto contactCalls = mock::calls.size();
    for (const auto transition : {PenEventState::Hover, PenEventState::Leave}) {
        pen.state = static_cast<uint16_t>(transition);
        injector.InjectPenEvent(pen);
    }
    check(mock::calls.size() == contactCalls, "late hover/leave cannot interrupt a contact stroke");
    pen.state = static_cast<uint16_t>(PenEventState::Move); pen.pressure = .2f; pen.roll_deg = -10;
    injector.InjectPenEvent(pen);
    check((mock::calls.back().points[0].penInfo.pointerInfo.pointerFlags & POINTER_FLAG_UPDATE) != 0, "pen MOVE emitted");
    check(mock::calls.back().points[0].penInfo.pressure == 204 && mock::calls.back().points[0].penInfo.rotation == 350, "pen MOVE values retained");
    pen.state = static_cast<uint16_t>(PenEventState::Up);
    injector.InjectPenEvent(pen);

    check((mock::calls.back().points[0].penInfo.pointerInfo.pointerFlags & POINTER_FLAG_UP) != 0, "pen UP emitted");

    // Hover keeps the pointer in range; Leave exits range. Invalid duplicate
    // UP/MOVE and Leave outside range must not create phantom strokes.
    pen.state = static_cast<uint16_t>(PenEventState::Hover);
    injector.InjectPenEvent(pen);
    auto flags = mock::calls.back().points[0].penInfo.pointerInfo.pointerFlags;
    check((flags & (POINTER_FLAG_INRANGE | POINTER_FLAG_UPDATE)) == (POINTER_FLAG_INRANGE | POINTER_FLAG_UPDATE), "pen hover is in range update");
    auto callCount = mock::calls.size();
    const auto hoverPosition = mock::calls.back().points[0].penInfo.pointerInfo.ptPixelLocation;
    auto gesture = pen;
    gesture.norm_x = -1.0f; gesture.norm_y = -1.0f; gesture.buttons = kPenFlagDoubleTap;
    injector.InjectPenEvent(gesture);
    check(mock::calls.size() == callCount, "an unmapped Pencil gesture never moves the pen to the display origin");
    pen.state = static_cast<uint16_t>(PenEventState::Move);
    injector.InjectPenEvent(pen);
    check(mock::calls.size() == callCount, "hover-only pen move cannot become a contact stroke");
    pen.state = static_cast<uint16_t>(PenEventState::Leave);
    pen.norm_x = 0; pen.norm_y = 1;
    injector.InjectPenEvent(pen);
    check((mock::calls.back().points[0].penInfo.pointerInfo.pointerFlags & POINTER_FLAG_INRANGE) == 0, "pen leave exits range");
    const auto leavePosition = mock::calls.back().points[0].penInfo.pointerInfo.ptPixelLocation;
    check(leavePosition.x == hoverPosition.x && leavePosition.y == hoverPosition.y,
          "pen leave uses last in-range position even if an old client supplies edge coordinates");
    callCount = mock::calls.size();
    injector.InjectPenEvent(pen);
    check(mock::calls.size() == callCount, "duplicate leave outside range ignored");
    pen.norm_x = .25f; pen.norm_y = .75f;

    pen.state = static_cast<uint16_t>(PenEventState::Hover);
    injector.InjectPenEvent(pen);
    const auto penBeforeReset = mock::calls.back().device;
    check(injector.RecreateDevices(), "manual recovery reinitializes pen and touch");
    injector.InjectPenEvent(pen);
    check(mock::calls.back().device != penBeforeReset &&
          (mock::calls.back().points[0].penInfo.pointerInfo.pointerFlags & POINTER_FLAG_NEW) != 0,
          "first hover after manual recovery starts a new Windows Ink pointer");
    pen.state = static_cast<uint16_t>(PenEventState::Leave);
    injector.InjectPenEvent(pen);

    // A failed Down is not committed locally: the retry must still be a new
    // Down, and only its successful API call can start later Move events.
    pen.state = static_cast<uint16_t>(PenEventState::Down);
    mock::failNextInject = true;
    injector.InjectPenEvent(pen);
    callCount = mock::calls.size();
    injector.InjectPenEvent(pen);
    check(mock::calls.size() == callCount + 1, "failed Down can be retried");
    flags = mock::calls.back().points[0].penInfo.pointerInfo.pointerFlags;
    check((flags & (POINTER_FLAG_NEW | POINTER_FLAG_DOWN)) == (POINTER_FLAG_NEW | POINTER_FLAG_DOWN), "retry after failed Down remains NEW/DOWN");
    pen.state = static_cast<uint16_t>(PenEventState::Cancel);
    injector.InjectPenEvent(pen);
    flags = mock::calls.back().points[0].penInfo.pointerInfo.pointerFlags;
    check((flags & (POINTER_FLAG_UP | POINTER_FLAG_CANCELED)) == (POINTER_FLAG_UP | POINTER_FLAG_CANCELED), "pen cancellation emits canceled UP");
    pen.state = static_cast<uint16_t>(PenEventState::Down);
    mock::failNextInject = true;
    injector.InjectPenEvent(pen);
    pen.state = static_cast<uint16_t>(PenEventState::Move);
    injector.InjectPenEvent(pen);
    flags = mock::calls.back().points[0].penInfo.pointerInfo.pointerFlags;
    check((flags & (POINTER_FLAG_NEW | POINTER_FLAG_DOWN | POINTER_FLAG_INCONTACT)) ==
          (POINTER_FLAG_NEW | POINTER_FLAG_DOWN | POINTER_FLAG_INCONTACT),
          "failed pen DOWN resumes with DOWN on the next real MOVE");

    std::vector<TouchPoint> fingers;
    for (uint32_t id = 1; id <= 10; ++id) fingers.push_back(TouchPoint{id, 1, 0, id / 11.0f, .5f, 9, 11, .5f});
    injector.InjectTouchBatch(fingers);
    check(mock::calls.back().points.size() == 10, "all ten simultaneous contacts emitted");
    for (size_t i = 0; i < 10; ++i) {
        const auto& t = mock::calls.back().points[i].touchInfo;
        check(mock::calls.back().points[i].type == PT_TOUCH, "touch pointer type");
        check((t.pointerInfo.pointerFlags & (POINTER_FLAG_NEW | POINTER_FLAG_DOWN | POINTER_FLAG_INCONTACT)) ==
              (POINTER_FLAG_NEW | POINTER_FLAG_DOWN | POINTER_FLAG_INCONTACT), "touch DOWN/NEW");
        check(t.pointerInfo.pointerId == i + 1, "touch contacts sorted by stable pointer id");
    }
    const auto keepaliveCount = mock::calls.size();
    mock::now += 60;
    injector.KeepTouchAlive();
    check(mock::calls.size() == keepaliveCount + 1 && mock::calls.back().points.size() == 10,
          "touch keepalive repeats all active contacts");
    for (const auto& info : mock::calls.back().points) {
        const auto flags = info.touchInfo.pointerInfo.pointerFlags;
        check((flags & (POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT)) ==
              (POINTER_FLAG_UPDATE | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT),
              "touch keepalive preserves active contact state");
    }
    mock::now += 10;
    injector.KeepTouchAlive();
    check(mock::calls.size() == keepaliveCount + 1, "touch keepalive skips frames within 50 ms of a successful batch");
    fingers.clear();
    fingers.push_back(TouchPoint{2, 2, 0, .3f, .4f, 9, 11, .5f});
    injector.InjectTouchBatch(fingers);
    check(mock::calls.back().points.size() == 10, "untouched contacts persist in simultaneous frame");
    size_t moved = 0;
    for (const auto& info : mock::calls.back().points) {
        const auto& t = info.touchInfo;
        check(t.pointerInfo.pointerFlags & POINTER_FLAG_INCONTACT, "other fingers remain in contact");
        if (t.pointerInfo.pointerId == 2) moved = (t.pointerInfo.pointerFlags & POINTER_FLAG_UPDATE) != 0;
    }
    check(moved == 1, "one finger update with nine held contacts");
    POINT lastSuccessfulTouchPosition{};
    for (const auto& info : mock::calls.back().points) {
        if (info.touchInfo.pointerInfo.pointerId == 1)
            lastSuccessfulTouchPosition = info.touchInfo.pointerInfo.ptPixelLocation;
    }
    fingers = {TouchPoint{1, 3, 0, .1f, .5f, 9, 11, .5f}, TouchPoint{2, 4, 0, .3f, .4f, 9, 11, .5f}};
    injector.InjectTouchBatch(fingers);
    check(mock::calls.back().points.size() == 10, "simultaneous finger UP and CANCEL with eight held");
    bool sawUp = false, sawCancel = false;
    for (const auto& info : mock::calls.back().points) {
        const auto& t = info.touchInfo;
        if (t.pointerInfo.pointerId == 1) sawUp = (t.pointerInfo.pointerFlags & POINTER_FLAG_UP) != 0;
        if (t.pointerInfo.pointerId == 2) sawCancel = (t.pointerInfo.pointerFlags & (POINTER_FLAG_UP | POINTER_FLAG_CANCELED)) ==
                                                       (POINTER_FLAG_UP | POINTER_FLAG_CANCELED);
    }
    check(sawUp && sawCancel, "touch UP and CANCEL flags preserved");
    for (const auto& info : mock::calls.back().points) {
        if (info.touchInfo.pointerInfo.pointerId == 1)
            check(info.touchInfo.pointerInfo.ptPixelLocation.x == lastSuccessfulTouchPosition.x &&
                  info.touchInfo.pointerInfo.ptPixelLocation.y == lastSuccessfulTouchPosition.y,
                  "touch UP reuses the last successful UPDATE coordinate");
    }

    // A rejected touch batch may leave local prebuilt state inconsistent with
    // the OS. Recovery must discard that device and start fresh on the retry.
    const auto priorDevice = mock::calls.back().device;
    callCount = mock::calls.size();
    injector.InjectTouchBatch({TouchPoint{99, 2, 0, .4f, .5f, 9, 11, .5f}});
    check(mock::calls.size() == callCount, "stray touch MOVE cannot create a contact");
    mock::failNextInject = true;
    injector.InjectTouchBatch({TouchPoint{42, 1, 0, .4f, .5f, 9, 11, .5f}});
    fingers = {TouchPoint{42, 1, 0, .4f, .5f, 9, 11, .5f}};
    injector.InjectTouchBatch(fingers);
    check(mock::calls.back().device != priorDevice, "failed touch injection recreates device");
    check((mock::calls.back().points[0].touchInfo.pointerInfo.pointerFlags &
           (POINTER_FLAG_NEW | POINTER_FLAG_DOWN)) == (POINTER_FLAG_NEW | POINTER_FLAG_DOWN),
          "touch retry starts a fresh pointer lifecycle");
    mock::failNextInject = true;
    injector.InjectTouchBatch({TouchPoint{42, 2, 0, .42f, .52f, 9, 11, .5f}});
    injector.InjectTouchBatch({TouchPoint{42, 2, 0, .44f, .54f, 9, 11, .5f}});
    check((mock::calls.back().points[0].touchInfo.pointerInfo.pointerFlags &
           (POINTER_FLAG_NEW | POINTER_FLAG_DOWN | POINTER_FLAG_INCONTACT)) ==
          (POINTER_FLAG_NEW | POINTER_FLAG_DOWN | POINTER_FLAG_INCONTACT),
          "failed active touch MOVE resumes with DOWN on the next real MOVE");
    const auto recoveryTouchDevice = mock::calls.back().device;
    injector.RecreateDevices();
    injector.InjectTouchBatch(fingers);
    check(mock::calls.back().device != recoveryTouchDevice, "manual recovery replaces touch device");
    check((mock::calls.back().points[0].touchInfo.pointerInfo.pointerFlags & POINTER_FLAG_NEW) != 0,
          "same contact ID can start after manual recovery");
    mock::failNextInject = true;
    injector.InjectTouchBatch({TouchPoint{43, 1, 0, .45f, .55f, 9, 11, .5f}});
    injector.InjectTouchBatch({TouchPoint{43, 2, 0, .46f, .56f, 9, 11, .5f}});
    check((mock::calls.back().points[0].touchInfo.pointerInfo.pointerFlags &
           (POINTER_FLAG_NEW | POINTER_FLAG_DOWN | POINTER_FLAG_INCONTACT)) ==
          (POINTER_FLAG_NEW | POINTER_FLAG_DOWN | POINTER_FLAG_INCONTACT),
          "failed touch DOWN resumes with DOWN on the next real MOVE");

    // Synthetic pointer coordinates use a zero-based virtual desktop. A VDD
    // at a negative desktop origin must be translated without changing the
    // absolute target monitor rectangle used for normalizing input.
    mock::virtualScreenX = -2420;
    mock::virtualScreenY = 0;
    injector.SetTargetMonitorRect(RECT{-2420, 0, 0, 1668});
    pen.state = static_cast<uint16_t>(PenEventState::Down);
    injector.InjectPenEvent(pen);
    auto penPoint = mock::calls.back().points[0].penInfo.pointerInfo.ptPixelLocation;
    check(penPoint.x == 605 && penPoint.y == 1250,
          "negative-origin pen point subtracts virtual screen origin");
    pen.state = static_cast<uint16_t>(PenEventState::Up);
    injector.InjectPenEvent(pen);
    injector.InjectTouchBatch({TouchPoint{77, 1, 0, .5f, .25f, 9, 11, .5f}});
    check(mock::calls.back().points.size() == 1 &&
          mock::calls.back().points[0].touchInfo.pointerInfo.pointerId == 77,
          "changing the monitor rectangle discards contacts from the old layout");
    auto touchPoint = mock::calls.back().points[0].touchInfo.pointerInfo.ptPixelLocation;
    check(touchPoint.x == 1210 && touchPoint.y == 417,
          "negative-origin touch point subtracts virtual screen origin");

    // The optional compatibility path converts only enabled Ctrl strokes that
    // start in ZBrush; it remains a real Ctrl+left-drag and always cleans up.
    mock::foregroundWindow = reinterpret_cast<HWND>(123);
    mock::virtualScreenX = -2420;
    mock::virtualScreenY = 0;
    // Global gain applies in every app while the ZBrush-specific factor stays independent.
    pen.norm_x = .5f; pen.norm_y = .5f; pen.pressure = .4f;
    mock::foregroundWindow = nullptr;
    pen.reserved = 200u << kPenGlobalPressureStrengthShift;
    pen.state = static_cast<uint16_t>(PenEventState::Down);
    injector.InjectPenEvent(pen);
    check(mock::calls.back().points[0].penInfo.pressure == 819,
          "global 200 percent gain applies outside ZBrush");
    pen.state = static_cast<uint16_t>(PenEventState::Up);
    injector.InjectPenEvent(pen);
    mock::foregroundWindow = reinterpret_cast<HWND>(123);
    pen.reserved = (200u << kPenGlobalPressureStrengthShift) | (50u << kPenPressureStrengthShift);
    pen.state = static_cast<uint16_t>(PenEventState::Down);
    injector.InjectPenEvent(pen);
    check(mock::calls.back().points[0].penInfo.pressure == 409,
          "global and ZBrush gains multiply independently inside ZBrush");
    pen.state = static_cast<uint16_t>(PenEventState::Up);
    injector.InjectPenEvent(pen);
    const auto nativeCallsBefore = mock::calls.size();
    pen.norm_x = .5f; pen.norm_y = .5f; pen.state = static_cast<uint16_t>(PenEventState::Down);
    pen.reserved = kPenModifierCtrl; // Control without explicit mode stays native PT_PEN.
    injector.InjectPenEvent(pen);
    check(mock::calls.size() == nativeCallsBefore + 1 &&
          mock::calls.back().points[0].type == PT_PEN && !mock::injectedMouseLeftDown,
          "mode-off Ctrl stroke preserves native PT_PEN path");
    pen.state = static_cast<uint16_t>(PenEventState::Up);
    injector.InjectPenEvent(pen);

    pen.reserved = kPenModifierCtrl | kPenModifierZBrushMaskEnabled;
    pen.state = static_cast<uint16_t>(PenEventState::Down);
    injector.InjectPenEvent(pen);
    check(mock::injectedMouseLeftDown && mock::windowsCtrlDown && mock::injectedControlDowns == 1,
          "enabled iPad Ctrl starts a ZBrush-only Ctrl+left drag");
    const auto nativeCallsDuringMask = mock::calls.size();
    pen.state = static_cast<uint16_t>(PenEventState::Move);
    pen.norm_x = .55f; injector.InjectPenEvent(pen);
    pen.norm_x = .60f; injector.InjectPenEvent(pen);
    check(mock::calls.size() == nativeCallsDuringMask && mock::injectedMouseLeftDown,
          "two mask moves stay on the mouse drag path, not PT_PEN");
    pen.state = static_cast<uint16_t>(PenEventState::Up);
    injector.InjectPenEvent(pen);
    check(!mock::injectedMouseLeftDown && !mock::windowsCtrlDown && mock::injectedControlUps == 1,
          "ZBrush mask Up releases left button and iPad-synthesized Ctrl");
    const auto oldPenDevice = mock::calls.back().device;
    pen.reserved = kPenModifierZBrushMaskEnabled;
    pen.state = static_cast<uint16_t>(PenEventState::Down);
    pen.pressure = .8f;
    injector.InjectPenEvent(pen);
    check(mock::calls.back().device != oldPenDevice &&
          mock::calls.back().points[0].type == PT_PEN &&
          mock::calls.back().points[0].penInfo.pressure == 819,
          "first native post-mask stroke uses a refreshed PT_PEN device and keeps pressure");
    pen.state = static_cast<uint16_t>(PenEventState::Up);
    injector.InjectPenEvent(pen);

    // Pressure strength applies only to a native PT_PEN stroke whose Down hit
    // target is the foreground ZBrush client; gain is cached through the stroke.
    mock::foregroundWindow = reinterpret_cast<HWND>(123);
    pen.reserved = 200u << kPenPressureStrengthShift;
    pen.pressure = .4f;
    pen.state = static_cast<uint16_t>(PenEventState::Down);
    injector.InjectPenEvent(pen);
    check(mock::calls.back().points[0].type == PT_PEN &&
          mock::calls.back().points[0].penInfo.pressure == 819,
          "ZBrush 200 percent strength doubles Down pressure");
    pen.pressure = .7f;
    pen.reserved = 50u << kPenPressureStrengthShift; // Mid-stroke settings changes do not change this stroke.
    pen.state = static_cast<uint16_t>(PenEventState::Move);
    injector.InjectPenEvent(pen);
    check(mock::calls.back().points[0].penInfo.pressure == 1024,
          "ZBrush scaled pressure clamps at full pressure");
    pen.pressure = .3f;
    pen.state = static_cast<uint16_t>(PenEventState::Up);
    injector.InjectPenEvent(pen);
    check(mock::calls.back().points[0].penInfo.pressure == 614,
          "ZBrush stroke keeps cached strength through Up");

    pen.reserved = 50u << kPenPressureStrengthShift;
    pen.pressure = .4f;
    pen.state = static_cast<uint16_t>(PenEventState::Down);
    injector.InjectPenEvent(pen);
    check(mock::calls.back().points[0].penInfo.pressure == 204,
          "ZBrush 50 percent strength reduces pressure");
    pen.state = static_cast<uint16_t>(PenEventState::Up);
    injector.InjectPenEvent(pen);

    mock::overrideHitWindow = true;
    mock::hitWindowOverride = reinterpret_cast<HWND>(789); // Overlay/other target in the ZBrush bounds.
    pen.reserved = 200u << kPenPressureStrengthShift;
    pen.pressure = .4f;
    pen.state = static_cast<uint16_t>(PenEventState::Down);
    injector.InjectPenEvent(pen);
    check(mock::calls.back().points[0].penInfo.pressure == 409,
          "ZBrush strength is not applied when WindowFromPoint resolves a different target");
    pen.state = static_cast<uint16_t>(PenEventState::Up);
    injector.InjectPenEvent(pen);
    mock::overrideHitWindow = false;

    pen.reserved = 200u << kPenPressureStrengthShift;
    pen.pressure = .4f;
    pen.state = static_cast<uint16_t>(PenEventState::Down);
    injector.InjectPenEvent(pen);
    check(mock::calls.back().points[0].penInfo.pressure == 819,
          "reset-scope test begins with ZBrush-scaled pressure");
    injector.ResetActivePointers();
    mock::foregroundWindow = nullptr;
    pen.state = static_cast<uint16_t>(PenEventState::Down);
    injector.InjectPenEvent(pen);
    check(mock::calls.back().points[0].type == PT_PEN &&
          mock::calls.back().points[0].penInfo.pressure == 409,
          "input reset clears ZBrush gain before a Photoshop stroke");
    pen.state = static_cast<uint16_t>(PenEventState::Up);
    injector.InjectPenEvent(pen);
    mock::foregroundWindow = reinterpret_cast<HWND>(123);

    pen.reserved = 301u << kPenPressureStrengthShift; // Invalid values default to 1x.
    pen.pressure = .4f;
    pen.state = static_cast<uint16_t>(PenEventState::Down);
    injector.InjectPenEvent(pen);
    check(mock::calls.back().points[0].penInfo.pressure == 409,
          "out-of-range pressure strength defaults to native 1x");
    pen.state = static_cast<uint16_t>(PenEventState::Up);
    injector.InjectPenEvent(pen);

    pen.reserved = 200u << kPenPressureStrengthShift;
    pen.pressure = .4f;
    pen.state = static_cast<uint16_t>(PenEventState::Down);
    injector.InjectPenEvent(pen);
    check(mock::calls.back().points[0].penInfo.pressure == 819,
          "focus-scope test begins with ZBrush-scaled pressure");
    mock::foregroundWindow = nullptr; // Photoshop becomes foreground mid-stroke.
    injector.ValidateActiveInputTarget();
    auto cancelFlags = mock::calls.back().points[0].penInfo.pointerInfo.pointerFlags;
    check((cancelFlags & (POINTER_FLAG_UP | POINTER_FLAG_CANCELED)) ==
          (POINTER_FLAG_UP | POINTER_FLAG_CANCELED),
          "focus change cancels scoped ZBrush pen stroke");
    const auto afterFocusCancel = mock::calls.size();
    pen.pressure = .4f;
    pen.state = static_cast<uint16_t>(PenEventState::Move);
    injector.InjectPenEvent(pen);
    check(mock::calls.size() == afterFocusCancel,
          "scoped pressure stroke cannot leak its tail into Photoshop");

    pen.state = static_cast<uint16_t>(PenEventState::Up); // The canceled Up is ignored.
    injector.InjectPenEvent(pen);
    pen.reserved = 200u << kPenPressureStrengthShift;
    pen.state = static_cast<uint16_t>(PenEventState::Down);
    injector.InjectPenEvent(pen);
    check(mock::calls.back().points[0].penInfo.pressure == 409,
          "Photoshop setting remains native 1x pressure");
    pen.state = static_cast<uint16_t>(PenEventState::Up);
    injector.InjectPenEvent(pen);

    mock::foregroundWindow = reinterpret_cast<HWND>(123);
    mock::windowsCtrlDown = true; // Simulate a local Windows keyboard Ctrl.
    pen.reserved = kPenModifierZBrushMaskEnabled;
    pen.state = static_cast<uint16_t>(PenEventState::Down);
    injector.InjectPenEvent(pen);
    check(mock::injectedMouseLeftDown && mock::injectedControlDowns == 1,
          "local Windows Ctrl starts the gated ZBrush mouse fallback without key synthesis");
    pen.state = static_cast<uint16_t>(PenEventState::Up);
    injector.InjectPenEvent(pen);
    check(!mock::injectedMouseLeftDown && mock::windowsCtrlDown && mock::injectedControlUps == 1,
          "local physical Ctrl is never released by host cleanup");
    mock::windowsCtrlDown = false;

    pen.reserved = kPenModifierCtrl | kPenModifierZBrushMaskEnabled |
                   (200u << kPenPressureStrengthShift);
    pen.state = static_cast<uint16_t>(PenEventState::Down);
    injector.InjectPenEvent(pen);
    check(mock::injectedMouseLeftDown && mock::windowsCtrlDown,
          "focus-loss test starts compatibility stroke");
    mock::foregroundWindow = reinterpret_cast<HWND>(456);
    mock::failNextMouseUp = true;
    injector.ValidateActiveInputTarget();
    check(mock::injectedMouseLeftDown && mock::windowsCtrlDown,
          "failed focus-loss mouse-up retains left/Ctrl cleanup state for retry");
    injector.ValidateActiveInputTarget();
    check(!mock::injectedMouseLeftDown && !mock::windowsCtrlDown,
          "foreground loss retries real mouse-up then releases synthetic modifier");

    mock::foregroundWindow = reinterpret_cast<HWND>(123);
    mock::clientWidth = 1200;
    pen.state = static_cast<uint16_t>(PenEventState::Down);
    pen.norm_x = .25f;
    injector.InjectPenEvent(pen);
    check(mock::injectedMouseLeftDown, "window-boundary test starts compatibility stroke");
    pen.state = static_cast<uint16_t>(PenEventState::Move);
    pen.norm_x = 1.0f; // right edge is outside the half-open client rectangle
    const auto callsBeforeBoundaryCancel = mock::calls.size();
    injector.InjectPenEvent(pen);
    check(!mock::injectedMouseLeftDown && !mock::windowsCtrlDown &&
          mock::calls.size() == callsBeforeBoundaryCancel,
          "drag leaving ZBrush client cancels without forwarding a PT_PEN tail");
    mock::clientWidth = 2420;
    pen.norm_x = .5f;

    // With ZBrush not foreground, even enabled iPad Control must use the normal
    // pressure-capable PT_PEN path and inject no global keyboard/mouse events.
    mock::foregroundWindow = nullptr;
    const auto photoshopCallsBefore = mock::calls.size();
    pen.state = static_cast<uint16_t>(PenEventState::Down);
    injector.InjectPenEvent(pen);
    check(mock::calls.size() == photoshopCallsBefore + 1 &&
          mock::calls.back().points[0].type == PT_PEN && !mock::injectedMouseLeftDown &&
          !mock::windowsCtrlDown,
          "non-ZBrush target retains native pressure pen without synthetic modifiers");
    pen.state = static_cast<uint16_t>(PenEventState::Up);
    injector.InjectPenEvent(pen);
    injector.Shutdown();
    check(!injector.IsPenDeviceReady() && !injector.IsTouchDeviceReady(), "shutdown releases devices");
    std::cout << "PASS: production InputInjector mock trace: PT_PEN pressure/tilt/rotation and lifecycle, touch retention, WebRTC absolute-mouse mapping/button transitions/reset release, gated ZBrush Ctrl+mouse mask, local Ctrl preservation, and foreground-loss cleanup. No real pointer or keyboard API, cursor, or app was touched.\n";
    return 0;
}

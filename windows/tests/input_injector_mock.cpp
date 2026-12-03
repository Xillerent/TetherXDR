// Isolated dynamic test for the production InputInjector implementation.
// Every Windows pointer creation/injection API call is replaced locally; this
// test never creates OS pointer devices, moves the cursor, or sends keys.
#include <windows.h>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <vector>

#include "input/input_injector.h"

namespace mock {
struct Call { HSYNTHETICPOINTERDEVICE device; std::vector<POINTER_TYPE_INFO> points; };
inline std::vector<Call> calls;
inline int created = 0;
inline bool failNextInject = false;
inline int virtualScreenX = 0;
inline int virtualScreenY = 0;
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
inline ULONGLONG WINAPI Tick() { return 10000; }
inline int WINAPI SystemMetric(int metric) {
    if (metric == SM_XVIRTUALSCREEN) return virtualScreenX;
    if (metric == SM_YVIRTUALSCREEN) return virtualScreenY;
    assert(false && "unexpected system metric query");
    return 0;
}
inline BOOL WINAPI Cursor(LONG, LONG) { assert(false && "cursor movement must remain mocked"); return FALSE; }
inline UINT WINAPI Send(UINT, LPINPUT, int) { assert(false && "SendInput must remain mocked"); return 0; }
}

#define CreateSyntheticPointerDevice mock::Create
#define DestroySyntheticPointerDevice mock::Destroy
#define InjectSyntheticPointerInput mock::Inject
#define GetTickCount64 mock::Tick
#define GetSystemMetrics mock::SystemMetric
#define SetCursorPos mock::Cursor
#define SendInput mock::Send
#include "../src/input/input_injector.cpp"

using namespace tetherxdr;

static void check(bool ok, const char* message) {
    if (!ok) { std::cerr << "FAIL: " << message << '\n'; std::exit(1); }
}

int main() {
    InputInjector injector;
    check(injector.Initialize(), "mock pointer devices initialize");
    check(mock::created == 2 && injector.IsPenDeviceReady() && injector.IsTouchDeviceReady(), "PT_PEN and PT_TOUCH devices");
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
    pen.state = static_cast<uint16_t>(PenEventState::Move);
    injector.InjectPenEvent(pen);
    check(mock::calls.size() == callCount, "hover-only pen move cannot become a contact stroke");
    pen.state = static_cast<uint16_t>(PenEventState::Leave);
    injector.InjectPenEvent(pen);
    check((mock::calls.back().points[0].penInfo.pointerInfo.pointerFlags & POINTER_FLAG_INRANGE) == 0, "pen leave exits range");
    callCount = mock::calls.size();
    injector.InjectPenEvent(pen);
    check(mock::calls.size() == callCount, "duplicate leave outside range ignored");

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

    // A rejected touch batch may leave local prebuilt state inconsistent with
    // the OS. Recovery must discard that device and start fresh on the retry.
    const auto priorDevice = mock::calls.back().device;
    mock::failNextInject = true;
    injector.InjectTouchBatch({TouchPoint{42, 1, 0, .4f, .5f, 9, 11, .5f}});
    fingers = {TouchPoint{42, 1, 0, .4f, .5f, 9, 11, .5f}};
    injector.InjectTouchBatch(fingers);
    check(mock::calls.back().device != priorDevice, "failed touch injection recreates device");
    check((mock::calls.back().points[0].touchInfo.pointerInfo.pointerFlags &
           (POINTER_FLAG_NEW | POINTER_FLAG_DOWN)) == (POINTER_FLAG_NEW | POINTER_FLAG_DOWN),
          "touch retry starts a fresh pointer lifecycle");
    const auto recoveryTouchDevice = mock::calls.back().device;
    injector.RecreateDevices();
    injector.InjectTouchBatch(fingers);
    check(mock::calls.back().device != recoveryTouchDevice, "manual recovery replaces touch device");
    check((mock::calls.back().points[0].touchInfo.pointerInfo.pointerFlags & POINTER_FLAG_NEW) != 0,
          "same contact ID can start after manual recovery");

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
    injector.InjectTouchBatch({TouchPoint{77, 1, 0, .5f, .25f, 9, 11, .5f}});
    check(mock::calls.back().points.size() == 1 &&
          mock::calls.back().points[0].touchInfo.pointerInfo.pointerId == 77,
          "changing the monitor rectangle discards contacts from the old layout");
    auto touchPoint = mock::calls.back().points[0].touchInfo.pointerInfo.ptPixelLocation;
    check(touchPoint.x == 1210 && touchPoint.y == 417,
          "negative-origin touch point subtracts virtual screen origin");
    injector.Shutdown();
    check(!injector.IsPenDeviceReady() && !injector.IsTouchDeviceReady(), "shutdown releases devices");
    std::cout << "PASS: production InputInjector mock API trace: PT_PEN pressure/tilt/rotation, DOWN/MOVE/UP, hover/leave, cancel and failed-injection recovery; 10-contact touch retention. No real pointer API, cursor, keyboard, or app was touched.\n";
    return 0;
}

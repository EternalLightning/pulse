// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "app/window_placement.h"
#include <iostream>
#include <limits>

static int failures = 0;
static void CheckRect(const RECT& actual, const RECT& expected, const char* name) {
    const bool pass = EqualRect(&actual, &expected) != FALSE;
    std::cout << (pass ? "[PASS] " : "[FAIL] ") << name << std::endl;
    if (!pass) ++failures;
}
static void Check(const RECT& saved, const RECT& work, const RECT& expected, const char* name) {
    CheckRect(pulse::app::ConstrainRestoredWindowRect(saved, work), expected, name);
}

static void CheckRemoteResize() {
    const HWND hwnd = CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPEDWINDOW,
        100, 100, 900, 700, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!hwnd) {
        std::cout << "[FAIL] create a window for the remote resize test" << std::endl;
        ++failures;
        return;
    }
    pulse::app::LocalWindowPlacement placement;
    placement.Remember(hwnd, true);
    const RECT local = placement.rect;
    SetWindowPos(hwnd, nullptr, 0, 0, 540, 420, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    placement.Remember(hwnd, false);
    CheckRect(placement.rect, local, "remote resize leaves the remembered local placement intact");
    placement.Remember(hwnd, true);
    CheckRect(placement.rect, {local.left, local.top, local.left + 540, local.top + 420},
        "local resize replaces the remembered placement");
    DestroyWindow(hwnd);
}

int main() {
    CheckRemoteResize();
    using pulse::app::InitialWindowRect;
    CheckRect(InitialWindowRect({0, 40, 2560, 1440}, 120), {280, 140, 2280, 1340},
        "first launch centers a DPI-scaled window inside the taskbar-adjusted work area");
    CheckRect(InitialWindowRect({0, 0, 1366, 728}, 144), {0, 0, 1366, 728},
        "first launch fits high-DPI defaults inside a smaller work area");
    CheckRect(InitialWindowRect({-1920, 48, 0, 1080}, 96), {-1760, 84, -160, 1044},
        "initial placement keeps the coordinates of a left-hand work area");
    RECT initial{};
    MONITORINFO primary{sizeof(primary)};
    GetMonitorInfoW(MonitorFromPoint({}, MONITOR_DEFAULTTOPRIMARY), &primary);
    const bool initial_ok = pulse::app::PrimaryInitialWindowRect(initial) &&
        initial.left >= primary.rcWork.left && initial.top >= primary.rcWork.top &&
        initial.right <= primary.rcWork.right && initial.bottom <= primary.rcWork.bottom;
    std::cout << (initial_ok ? "[PASS] " : "[FAIL] ") << "initial placement fits the actual primary monitor" << std::endl;
    if (!initial_ok) ++failures;
    const RECT work{0, 0, 1920, 1040};
    Check({100, 100, 1100, 800}, work, {100, 100, 1100, 800}, "visible rectangle preserved");
    Check({2500, 200, 3500, 900}, work, {920, 200, 1920, 900}, "removed right monitor");
    Check({-1800, 100, -800, 800}, work, {0, 100, 1000, 800}, "removed left monitor");
    Check({100, -1600, 1100, -900}, work, {100, 0, 1100, 700}, "removed upper monitor");
    Check({-200, -100, 3000, 2000}, work, work, "oversized rectangle shrinks to work area");
    Check({-1800, 40, -800, 740}, {-1920, 40, 0, 1080}, {-1800, 40, -800, 740}, "negative-coordinate monitor retained");
    Check({100, 0, 1100, 700}, {0, 40, 1920, 1080}, {100, 40, 1100, 740}, "top taskbar work area respected");
    Check({0, 0, 0, 0}, work, {0, 0, 0, 0}, "empty session rectangle left for defaults");
    Check({std::numeric_limits<LONG>::min(), 0, std::numeric_limits<LONG>::max(), 1000}, work,
        {0, 0, 1920, 1000}, "malformed extreme coordinates do not overflow");
    const RECT missing{30000, 30000, 31000, 30700};
    const auto restored = pulse::app::ConstrainRestoredWindowRect(missing);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    const bool pass = GetMonitorInfoW(MonitorFromRect(&restored, MONITOR_DEFAULTTONULL), &info) &&
        restored.left >= info.rcWork.left && restored.top >= info.rcWork.top &&
        restored.right <= info.rcWork.right && restored.bottom <= info.rcWork.bottom;
    std::cout << (pass ? "[PASS] " : "[FAIL] ") << "actual monitor lookup constrains missing-monitor rectangle" << std::endl;
    if (!pass) ++failures;
    std::cout << "RESULT failures=" << failures << std::endl;
    return failures ? 1 : 0;
}

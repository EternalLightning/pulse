// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once
#include "../common/windows_compat.h"
#include <algorithm>
#include <cstdint>

namespace pulse::app {

inline bool WindowPlacementRestoresMaximized(const WINDOWPLACEMENT& placement) {
    return placement.showCmd == SW_SHOWMAXIMIZED ||
        ((placement.flags & WPF_RESTORETOMAXIMIZED) != 0 &&
         (placement.showCmd == SW_SHOWMINIMIZED || placement.showCmd == SW_MINIMIZE ||
          placement.showCmd == SW_SHOWMINNOACTIVE));
}

inline bool IsLocalDesktopSession() {
    DWORD session_id = 0;
    return GetSystemMetrics(SM_REMOTESESSION) == 0 &&
        ProcessIdToSessionId(GetCurrentProcessId(), &session_id) &&
        session_id == WTSGetActiveConsoleSessionId();
}

struct LocalWindowPlacement {
    RECT rect{};
    bool maximized = false;

    void Remember(HWND hwnd, bool local_session) {
        if (!local_session) return;
        WINDOWPLACEMENT placement{sizeof(placement)};
        if (!GetWindowPlacement(hwnd, &placement) || IsRectEmpty(&placement.rcNormalPosition)) return;
        rect = placement.rcNormalPosition;
        maximized = IsZoomed(hwnd) || WindowPlacementRestoresMaximized(placement);
    }
};

inline RECT ConstrainRestoredWindowRect(const RECT& saved, const RECT& work) {
    const int64_t work_width = static_cast<int64_t>(work.right) - work.left;
    const int64_t work_height = static_cast<int64_t>(work.bottom) - work.top;
    const int64_t saved_width = static_cast<int64_t>(saved.right) - saved.left;
    const int64_t saved_height = static_cast<int64_t>(saved.bottom) - saved.top;
    if (work_width <= 0 || work_height <= 0 || saved_width <= 0 || saved_height <= 0) return saved;
    const auto width = std::min(saved_width, work_width);
    const auto height = std::min(saved_height, work_height);
    const auto left = std::clamp<int64_t>(saved.left, work.left, static_cast<int64_t>(work.right) - width);
    const auto top = std::clamp<int64_t>(saved.top, work.top, static_cast<int64_t>(work.bottom) - height);
    return {static_cast<LONG>(left), static_cast<LONG>(top),
        static_cast<LONG>(left + width), static_cast<LONG>(top + height)};
}

inline RECT InitialWindowRect(const RECT& work, UINT dpi) {
    const int width = MulDiv(1600, static_cast<int>(dpi), 96);
    const int height = MulDiv(960, static_cast<int>(dpi), 96);
    const LONG x = work.left + std::max(0L, (work.right - work.left - width) / 2);
    const LONG y = work.top + std::max(0L, (work.bottom - work.top - height) / 2);
    return ConstrainRestoredWindowRect({x, y, x + width, y + height}, work);
}

inline bool PrimaryInitialWindowRect(RECT& rectangle) {
    const HMONITOR monitor = MonitorFromPoint(POINT{}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO info{sizeof(info)};
    if (!GetMonitorInfoW(monitor, &info)) return false;
    UINT x = 96, y = 96;
    if (FAILED(GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &x, &y)) || !x) x = 96;
    rectangle = InitialWindowRect(info.rcWork, x);
    return true;
}

inline RECT ConstrainRestoredWindowRect(const RECT& saved) {
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(MonitorFromRect(&saved, MONITOR_DEFAULTTONEAREST), &info)) return saved;
    return ConstrainRestoredWindowRect(saved, info.rcWork);
}

} // namespace pulse::app

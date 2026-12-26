// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once
#include "app_state.h"
#include <windowsx.h>
#include <algorithm>
#include <cmath>

namespace pulse {
inline AppState::SidebarSplitter SidebarResizeHit(const AppState& s, int x, int y) {
    using Splitter = AppState::SidebarSplitter;
    const float width = static_cast<float>(s.compositor.Width());
    const float height = static_cast<float>(s.compositor.Height());
    const auto bounds = s.renderer.SidebarRect(width, height);
    if (!ui::SidebarRailLayout(bounds.left, s.scale) && std::abs(x - bounds.left) <= 4 * s.scale &&
        y >= s.renderer.TitleBarHeight() && y < height - s.renderer.StatusHeight())
        return Splitter::Tabs;
    if (!ui::SidebarRailLayout(bounds.right - bounds.left, s.scale) && std::abs(x - bounds.right) <= 4 * s.scale &&
        y >= (s.renderer.VerticalTabs() ? s.renderer.SidebarHomeRect(width).top : bounds.top) && y < bounds.bottom)
        return Splitter::Navigation;
    return Splitter::None;
}

inline bool HandleSidebarResize(AppState* s, HWND hwnd, UINT message, LPARAM lp) {
    using Splitter = AppState::SidebarSplitter;
    if (!s) return false;
    if (message == WM_LBUTTONDOWN) {
        s->sidebarSplitter = SidebarResizeHit(*s, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        if (s->sidebarSplitter == Splitter::None) return false;
        SetCapture(hwnd);
        return true;
    }
    if (s->sidebarSplitter == Splitter::None) return false;
    if (message == WM_MOUSEMOVE) {
        if (s->sidebarSplitter == Splitter::Tabs) {
            const float window = static_cast<float>(s->compositor.Width());
            if (ui::SidebarRailLayout(s->renderer.VerticalTabsWidth(window), s->scale)) return true;
            const int width = std::clamp(static_cast<int>(std::lround(GET_X_LPARAM(lp) / s->scale)),
                static_cast<int>(ui::kSidebarMinWidthDip), static_cast<int>(s->renderer.VerticalTabsMaxWidthDip(window)));
            s->appPrefs.vertical_tabs_width = width;
            s->renderer.SetVerticalTabsWidthDip(static_cast<float>(width));
            InvalidateRect(hwnd, nullptr, FALSE);
            return true;
        }
        // Explorer-style limit: the window decides how far the splitter goes.
        const int max_width = static_cast<int>(std::lround(
            s->renderer.SidebarMaxWidthDip(static_cast<float>(s->compositor.Width()))));
        const int width = std::clamp(static_cast<int>(std::lround((GET_X_LPARAM(lp) -
            s->renderer.VerticalTabsWidth(static_cast<float>(s->compositor.Width()))) / s->scale)),
            static_cast<int>(ui::kSidebarMinWidthDip), max_width);
        s->appPrefs.sidebar_width = width;
        s->renderer.SetSidebarWidthDip(static_cast<float>(width));
        InvalidateRect(hwnd, nullptr, FALSE);
        return true;
    }
    if (message == WM_LBUTTONUP || message == WM_CAPTURECHANGED || message == WM_CANCELMODE) {
        s->sidebarSplitter = Splitter::None;
        if (GetCapture() == hwnd) ReleaseCapture();
        if (!s->isolatedTest) s->appPrefs.ScheduleSave(GetTickCount64());
        return message == WM_LBUTTONUP;
    }
    return false;
}
}

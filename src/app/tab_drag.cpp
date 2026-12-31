// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "tab_drag.h"
#include "app_internal.h"
#include "../ui/animation_clock.h"

#include <algorithm>
#include <cmath>

namespace pulse {

using Kind = TabDropKind;
using Strip = ui::MainRenderer::TabStripMetrics;
constexpr uint64_t kMergeDelay = 180;

struct TabDragGeometry {
    ui::WindowViewModel chrome;
    Strip strip;
    std::wstring title;
    HWND image = nullptr;
    Kind image_kind = Kind::Cancel;
    float scale = 1;
    int width = 0, height = 0;
    int scroll = 0;
    uint64_t scroll_time = 0;

    ~TabDragGeometry() {
        if (image) DestroyWindow(image);
    }
};

namespace {
bool Current(const AppState& s) {
    const auto& drag = s.tabDrag;
    const auto& items = s.window_tabs.items;
    if (!s.pane || drag.index < 0 || static_cast<size_t>(drag.index) >= items.size() ||
        (drag.source && drag.source != items[drag.index].get())) return false;
    if (!drag.active) return true;
    if (!drag.geometry || drag.order.size() != items.size()) return false;
    const auto& g = *drag.geometry;
    if (s.scale != g.scale || s.compositor.Width() != g.width || s.compositor.Height() != g.height ||
        s.renderer.VerticalTabs() != g.strip.vertical || (!drag.from_chip && s.window_tabs.Active() != drag.source))
        return false;
    for (size_t i = 0; i < items.size(); ++i) {
        const auto& view = g.chrome.tabs[i];
        if (items[i].get() != drag.order[i] || items[i]->pinned != view.pinned ||
            items[i]->tab_group != (view.group < 0 ? 0 : g.chrome.tab_groups[view.group].id)) return false;
    }
    return std::equal(g.chrome.tab_groups.begin(), g.chrome.tab_groups.end(),
        s.window_tabs.tab_groups.begin(), s.window_tabs.tab_groups.end(), [](const auto& a, const auto& b) {
            return a.id == b.id && a.collapsed == b.collapsed && a.name == b.name;
        });
}

void ClearSlides(AppState& s) {
    s.tabTracks.clear();
    s.tabOffsets.clear();
    s.chipTracks.clear();
    s.chipOffsets.clear();
}

float Offset(const auto& map, auto key) {
    auto it = map.find(key);
    return it == map.end() ? 0.0f : it->second;
}

bool Begin(AppState& s) {
    auto& drag = s.tabDrag;
    const auto& items = s.window_tabs.items;
    drag.geometry = std::make_shared<TabDragGeometry>();
    auto& g = *drag.geometry;
    g.width = s.compositor.Width();
    g.height = s.compositor.Height();
    g.scale = s.scale;
    app::FillWindowTabStrip(g.chrome, s.window_tabs);
    g.chrome.show_pinned_tab_names = s.appPrefs.show_pinned_tab_names;
    g.chrome.tab_drag_index = drag.index;
    g.chrome.vertical_tabs = s.renderer.VerticalTabs();
    s.renderer.ScrollDraggedTabs(0, ui::AnimationTimeMs());
    g.strip = s.renderer.ComputeTabStrip(g.chrome, static_cast<float>(g.width));
    if (drag.from_chip) {
        if (!g.strip.ChipById(drag.group_id) || items[drag.index]->tab_group != drag.group_id) return false;
        while (static_cast<size_t>(drag.index + drag.run_length) < items.size() &&
            items[drag.index + drag.run_length]->tab_group == drag.group_id) ++drag.run_length;
        g.title = g.chrome.tab_groups[g.chrome.tabs[drag.index].group].name;
        if (g.title.empty()) g.title = l10n::Pick(L"标签组", L"Tab group");
    } else {
        if (!g.strip.Tab(drag.index)) return false;
        g.title = g.chrome.tabs[drag.index].title;
    }
    drag.source = items[drag.index].get();
    for (const auto& item : items) drag.order.push_back(item.get());
    drag.active = true;
    drag.lift.TickHover(true, GetTickCount64(), s.renderer.MotionEnabled() && !s.shot_high_contrast);
    ClearSlides(s);
    s.tooltipText.clear();
    return true;
}

// Keep the strip in model order. Only the neighbors of the insertion line move,
// so a pointer crossing many tabs in one message still resolves the correct slot.
void MakeRoom(AppState& s, float line) {
    const auto& strip = s.tabDrag.geometry->strip;
    const auto now = std::chrono::steady_clock::now();
    const auto slide = [&](auto& tracks, auto& offsets, auto key, float goal) {
        const float value = Offset(offsets, key);
        if (auto it = tracks.find(key); it != tracks.end() && it->second.end == goal) return;
        if (value == goal) tracks.erase(key);
        else tracks[key] = {value, 150, now, goal};
    };
    const auto delta = [&](const auto& item) {
        if (line < 0) return 0.0f;
        if (std::abs(item.right - line) <= 5 * s.scale) return -3 * s.scale;
        if (std::abs(item.left - line) <= 5 * s.scale) return 3 * s.scale;
        return 0.0f;
    };
    if (!s.renderer.MotionEnabled() || s.shot_high_contrast) return;
    for (int i = 0; i < static_cast<int>(s.tabDrag.order.size()); ++i)
        if (const auto* slot = strip.Tab(i))
            slide(s.tabTracks, s.tabOffsets, s.tabDrag.order[i], delta(*slot) / std::max(1.0f, strip.pitch));
    for (const auto& group : s.window_tabs.tab_groups)
        if (const auto* chip = strip.ChipById(group.id))
            slide(s.chipTracks, s.chipOffsets, group.id, delta(*chip));
}

TabDrop ResolveStrip(AppState& s, float along, int& candidate) {
    const auto& drag = s.tabDrag;
    const auto& strip = drag.geometry->strip;
    const auto& items = s.window_tabs.items;
    const int n = static_cast<int>(items.size());
    const int pins = static_cast<int>(std::find_if(items.begin(), items.end(),
        [](const auto& tab) { return !tab->pinned; }) - items.begin());
    const auto insert = [&](int at, float line, int group = 0) -> TabDrop {
        if (drag.source->pinned ? (at > pins || group) : at < pins) return {};
        if (at >= drag.index && at <= drag.index + drag.run_length &&
            (drag.from_chip || group == drag.source->tab_group)) return {};
        return {Kind::Insert, at, group, line};
    };
    float last = strip.x0;
    for (int i = 0; i < n;) {
        const int group = items[i]->tab_group;
        int end = i + 1;
        if (group) while (end < n && items[end]->tab_group == group) ++end;
        const auto* chip = group ? strip.ChipById(group) : nullptr;
        if (chip) {
            const float offset = Offset(s.chipOffsets, group);
            const float edge = std::min(8 * s.scale, (chip->right - chip->left) * 0.18f);
            if (along < chip->left + offset + edge) return insert(i, chip->left - 2 * s.scale);
            if (along < chip->right + offset) {
                if (drag.from_chip) return insert(i, chip->left - 2 * s.scale);
                if (drag.source->pinned || drag.source->tab_group == group) return {};
                return {Kind::JoinGroup, end, group};
            }
            last = chip->right;
            if (drag.from_chip && strip.Tab(end - 1)) {
                last = strip.Tab(end - 1)->right;
                if (along < last) {
                    if (along < (chip->left + last) * 0.5f) return insert(i, chip->left - 2 * s.scale);
                    return insert(end, last + 2 * s.scale);
                }
                i = end;
                continue;
            }
        }
        for (int k = i; k < end; ++k) {
            const auto* slot = strip.Tab(k);
            if (!slot) continue;
            const float offset = Offset(s.tabOffsets, items[k].get()) * strip.pitch;
            const float center = (slot->left + slot->right) * 0.5f + offset;
            const float width = slot->right - slot->left;
            last = slot->right;
            if (along >= last + offset) continue;
            if (along >= slot->left + offset && k >= drag.index && k < drag.index + drag.run_length) return {};
            const float slack = drag.candidate == k ? std::min(6 * s.scale, width * 0.12f) : 0;
            if (!drag.from_chip && std::abs(along - center) <= width * 0.25f + slack &&
                CanSplitLayoutTabs(s, drag.index, k)) candidate = k;
            const bool after = along > center || (along == center && drag.index < k);
            const int at = after ? k + 1 : k;
            const bool inside = group && (at < end || (drag.source->tab_group == group && at == end &&
                along < last + offset - 5 * s.scale));
            return insert(at, after ? last + 2 * s.scale : slot->left - 2 * s.scale, inside ? group : 0);
        }
        i = end;
    }
    return insert(n, last + 2 * s.scale);
}

void Choose(AppState& s, uint64_t now) {
    auto& drag = s.tabDrag;
    auto& g = *drag.geometry;
    const auto& strip = g.strip;
    const float along = static_cast<float>(strip.vertical ? drag.point.y : drag.point.x);
    const float cross = static_cast<float>(strip.vertical ? drag.point.x : drag.point.y);
    const float start = strip.vertical ? strip.viewport.top : strip.viewport.left;
    const float end = strip.vertical ? strip.viewport.bottom : strip.viewport.right;
    const float tolerance = (drag.drop.kind == Kind::Split ? 9 : 4) * s.scale;
    const float lower = strip.y - tolerance;
    const float upper = strip.y + strip.h + tolerance;
    int candidate = -1, scroll = 0;
    TabDrop drop;
    if (drag.point.x < 0 || drag.point.x >= g.width || drag.point.y < 0 || drag.point.y >= g.height) {
        POINT screen = drag.point;
        if (!drag.from_chip && ClientToScreen(s.hwnd, &screen))
            drop = ResolveExternalTabDrop(s, drag.index, screen);
    } else if (cross >= lower && cross <= upper && along >= start && along < end) {
        drop = ResolveStrip(s, along, candidate);
        const float edge = std::min(20 * s.scale, (end - start) / 5);
        if (along < start + edge && strip.scroll_offset > 0) scroll = -1;
        if (along >= end - edge && strip.scroll_offset < strip.scroll_max) scroll = 1;
        if (scroll) candidate = -1;
    }
    if (scroll != g.scroll) {
        s.renderer.ScrollDraggedTabs(0, ui::AnimationTimeMs());
        g.scroll = scroll;
        g.scroll_time = ui::AnimationTimeMs();
    }
    if (candidate != drag.candidate) {
        drag.candidate = candidate;
        drag.due = candidate >= 0 ? now + kMergeDelay : 0;
    }
    if (candidate >= 0 && (!drag.due || now >= drag.due)) {
        drag.due = 0;
        drop = {Kind::Split, candidate, 0, -1, nullptr, drag.order[candidate]};
    }
    if (drop.line >= 0) drop.line = std::clamp(drop.line, start, end);
    if (drag.drop.line != drop.line) MakeRoom(s, drop.line);
    drag.drop = drop;
}

std::wstring Action(Kind kind) {
    switch (kind) {
    case Kind::Detach: return l10n::Pick(L"新建窗口", L"New window");
    case Kind::Transfer: return l10n::Pick(L"移到此窗口", L"Move to window");
    case Kind::JoinPanes: return l10n::Pick(L"合并窗格", L"Join panes");
    case Kind::Split: return l10n::Pick(L"左右分栏", L"Split side by side");
    case Kind::JoinGroup: return l10n::Pick(L"加入标签组", L"Join group");
    default: return {};
    }
}

bool External(Kind kind) {
    return kind == Kind::Detach || kind == Kind::Transfer || kind == Kind::JoinPanes;
}

bool UsesDragImage(const TabDrag& drag) {
    return External(drag.drop.kind) && drag.geometry->image_kind == drag.drop.kind;
}

void MoveImage(AppState& s) {
    const auto& drag = s.tabDrag;
    auto& g = *drag.geometry;
    const auto kind = drag.drop.kind;
    if (!External(kind)) {
        if (g.image && IsWindowVisible(g.image)) ShowWindow(g.image, SW_HIDE);
        return;
    }
    POINT pos = drag.point;
    if (!ClientToScreen(s.hwnd, &pos)) return;
    pos.x += static_cast<LONG>(14 * s.scale);
    pos.y += static_cast<LONG>(16 * s.scale);
    if (!g.image) {
        g.image = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW |
            WS_EX_TOPMOST | WS_EX_NOACTIVATE, L"STATIC", nullptr, WS_POPUP,
            0, 0, 0, 0, s.hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!g.image) return;
    }
    // Rasterize only when changing action. Pointer motion only translates the window.
    if (g.image_kind != kind) {
        const auto theme = ui::IsHighContrast() ? ui::MakeHighContrastTheme() : ui::MakeTheme(s.darkMode, s.accentColor);
        const auto bitmap = s.renderer.CreateTabPreview(g.title, Action(kind), theme);
        BITMAP bits{};
        HDC dc = bitmap ? CreateCompatibleDC(nullptr) : nullptr;
        const auto previous = dc ? SelectObject(dc, bitmap) : nullptr;
        if (previous && previous != HGDI_ERROR && GetObjectW(bitmap, sizeof(bits), &bits)) {
            POINT origin{};
            SIZE size{bits.bmWidth, bits.bmHeight};
            BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
            if (UpdateLayeredWindow(g.image, nullptr, &pos, &size, dc, &origin, 0, &blend, ULW_ALPHA))
                g.image_kind = kind;
        }
        if (previous && previous != HGDI_ERROR) SelectObject(dc, previous);
        if (dc) DeleteDC(dc);
        if (bitmap) DeleteObject(bitmap);
    }
    if (g.image_kind == kind)
        SetWindowPos(g.image, nullptr, pos.x, pos.y, 0, 0, SWP_NOACTIVATE | SWP_NOSIZE | SWP_NOZORDER | SWP_SHOWWINDOW);
    else ShowWindow(g.image, SW_HIDE);
}
} // namespace

void FillTabStripView(const AppState& s, ui::WindowViewModel& vm) {
    app::FillWindowTabStrip(vm, s.window_tabs);
    vm.show_pinned_tab_names = s.appPrefs.show_pinned_tab_names;
    for (auto& tab : vm.tabs)
        tab.x_offset = Offset(s.tabOffsets, static_cast<const app::LayoutTab*>(tab.identity));
    for (auto& group : vm.tab_groups) group.x_offset = Offset(s.chipOffsets, group.id);
    const auto& drag = s.tabDrag;
    if (!drag.active || !Current(s)) return;
    vm.tab_drag_index = drag.index;
    vm.tab_drag_count = drag.run_length;
    vm.tab_drag_lift = drag.lift.value;
    vm.tab_drop_line = drag.drop.line;
    vm.tab_group_target = drag.drop.group;
    if (drag.due) {
        vm.tab_split_candidate = drag.candidate;
        const auto now = GetTickCount64();
        vm.tab_split_progress = now >= drag.due || !s.renderer.MotionEnabled() ? 1.0f :
            1.0f - static_cast<float>(drag.due - now) / kMergeDelay;
    }
    if (drag.drop.kind == Kind::Split && CanSplitLayoutTabs(s, drag.index, drag.drop.index))
        vm.tab_split_target = drag.drop.index;
}

void FillTabDragFeedback(const AppState& s, ui::WindowViewModel& vm) {
    if (vm.tab_drag_index < 0) return;
    const auto& drag = s.tabDrag;
    vm.hover_region = vm.tab_split_target >= 0 ? ui::HitTestResult::Tab : ui::HitTestResult::None;
    vm.hover_control_index = vm.tab_split_target;
    if (UsesDragImage(drag)) return;
    vm.drag_badge = Action(drag.drop.kind);
    if (vm.drag_badge.empty()) vm.drag_badge = drag.geometry->title;
    vm.drag_badge_x = static_cast<float>(drag.point.x);
    vm.drag_badge_y = static_cast<float>(drag.point.y);
}

bool UpdateTabDrag(AppState& s, int x, int y) {
    auto& drag = s.tabDrag;
    if (!Current(s)) {
        CancelTabDrag(s);
        return false;
    }
    if (!drag.active) {
        if (std::abs(x - drag.press.x) < GetSystemMetrics(SM_CXDRAG) &&
            std::abs(y - drag.press.y) < GetSystemMetrics(SM_CYDRAG)) return false;
        if (!Begin(s)) {
            CancelTabDrag(s);
            return false;
        }
    }
    const bool was_external = UsesDragImage(drag);
    drag.point = {x, y};
    Choose(s, GetTickCount64());
    MoveImage(s);
    // Only the layered image moves between external points. Existing animations
    // still request their own frames, independent of mouse message frequency.
    if (s.hwnd && (!was_external || !UsesDragImage(drag))) InvalidateRect(s.hwnd, nullptr, FALSE);
    return true;
}

bool TickTabDrag(AppState& s, uint64_t now) {
    auto& drag = s.tabDrag;
    if (!drag.active) return false;
    if (!Current(s)) {
        CancelWindowTransferDrag(s);
        return false;
    }
    auto& g = *drag.geometry;
    const bool animate = s.renderer.MotionEnabled() && !s.shot_high_contrast;
    drag.lift.TickHover(true, now, animate);
    if (g.scroll) {
        const uint64_t frame = ui::AnimationTimeMs();
        const float elapsed = static_cast<float>(std::min<uint64_t>(frame - g.scroll_time, 50));
        g.scroll_time = frame;
        if (elapsed > 0) {
            s.renderer.ScrollDraggedTabs(g.scroll * elapsed * 0.6f * s.scale, frame);
            g.strip = s.renderer.ComputeTabStrip(g.chrome, static_cast<float>(g.width));
            Choose(s, now);
        }
    } else if (drag.due && now >= drag.due) {
        Choose(s, now);
    }
    return drag.lift.Pending() || g.scroll || (drag.due && animate);
}

void CommitTabDrag(AppState& s) {
    if (!s.tabDrag.active || !Current(s)) {
        CancelTabDrag(s);
        return;
    }
    const auto drop = s.tabDrag.drop;
    const int from = s.tabDrag.index;
    const int end = from + s.tabDrag.run_length;
    const bool block = s.tabDrag.from_chip;
    POINT screen = s.tabDrag.point;
    CancelTabDrag(s);
    auto& tabs = s.window_tabs;
    if (External(drop.kind)) {
        if (ClientToScreen(s.hwnd, &screen)) CommitExternalTabDrop(s, from, screen, drop);
        return;
    }
    if (drop.kind == Kind::Split) {
        if (tabs.items[drop.index].get() == drop.target && CanSplitLayoutTabs(s, from, drop.index)) {
            CaptureTabStripLayout(s);
            SplitLayoutTabs(s, from, drop.index, false);
        }
        return;
    }
    if (drop.kind != Kind::Insert && drop.kind != Kind::JoinGroup) return;
    CaptureTabStripLayout(s);
    const auto* active = tabs.Active();
    if (!block) {
        tabs.items[from]->tab_group = drop.group;
        if (drop.group) {
            for (auto& group : tabs.tab_groups)
                if (group.id == drop.group) group.collapsed = false;
        }
    }
    auto begin = tabs.items.begin();
    if (drop.index < from) std::rotate(begin + drop.index, begin + from, begin + end);
    else if (drop.index > end) std::rotate(begin + from, begin + end, begin + drop.index);
    for (size_t i = 0; i < tabs.items.size(); ++i)
        if (tabs.items[i].get() == active) tabs.active = i;
    if (!block) {
        std::erase_if(tabs.tab_groups, [&](const auto& group) {
            return std::none_of(tabs.items.begin(), tabs.items.end(),
                [&](const auto& item) { return item->tab_group == group.id; });
        });
        app::NormalizeGroupRuns(tabs);
    }
}

void CancelTabDrag(AppState& s) {
    if (s.tabDrag.active) s.renderer.ScrollDraggedTabs(0, ui::AnimationTimeMs());
    s.tabDrag = {};
    ClearSlides(s);
    s.hitTestVmValid = false;
}

} // namespace pulse

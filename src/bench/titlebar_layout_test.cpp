// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "../ui/ui_renderer.h"
#include "../ui/ui_compositor.h"
#include "../ui/text_hit_ranges.h"
#include "../ui/toolbar_layout.h"
#include "../ui/address_search_layout.h"
#include "surface_scroll_cases.h"
#include "../common/localization.h"
#include "../app/app_internal.h"
#include "../app/tab_shortcuts.h"
#include "../app/tab_drag.h"
#include "../app/sidebar_resize.h"
#include "../common/user_storage.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <vector>

LRESULT CALLBACK WndProcImpl(HWND, UINT, WPARAM, LPARAM);

namespace {
int failures = 0;
void Check(bool ok, const char* text) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", text);
    if (!ok) ++failures;
}
pulse::ui::WindowViewModel MakeView(int count, bool grouped = false, bool named_pins = false) {
    pulse::ui::WindowViewModel vm;
    vm.show_pinned_tab_names = named_pins;
    for (int i = 0; i < count; ++i) {
        pulse::ui::TabView tab;
        tab.title = L"A long folder tab " + std::to_wstring(i + 1);
        tab.active = i == count - 1;
        tab.is_home = i % 3 == 0;
        tab.pinned = grouped && i < 3;
        if (grouped && i >= 3 && i < 11) { tab.group = 0; tab.color_rgb = 0x1685E8; }
        if (grouped && i >= 14 && i < 19) {
            tab.group = 1; tab.color_rgb = 0xA54FD2; tab.hidden = true;
        }
        vm.tabs.push_back(std::move(tab));
    }
    if (grouped) {
        pulse::ui::TabGroupView group;
        group.id = 1; group.name = L"Project files"; group.color_rgb = 0x1685E8;
        vm.tab_groups.push_back(group);
        group.id = 2; group.name = L"Collapsed group"; group.color_rgb = 0xA54FD2; group.collapsed = true;
        vm.tab_groups.push_back(group);
    }
    return vm;
}
bool CaptionHits(pulse::ui::MainRenderer& renderer, const pulse::ui::WindowViewModel& vm,
                 const D2D1_RECT_F& bounds, float scale) {
    using Hit = pulse::ui::HitTestResult;
    const Hit::Region regions[] = {Hit::Minimize, Hit::Maximize, Hit::Close};
    const float left = bounds.right - 138.0f * scale;
    for (int button = 0; button < 3; ++button)
        for (const float y : {1.0f, renderer.TitleBarHeight() * 0.5f, renderer.TitleBarHeight() - 1.0f})
            for (int sample = 0; sample < 5; ++sample) {
                const float x = left + (46.0f * button + 1.0f + 9.0f * sample) * scale;
                if (renderer.HitTest(vm, bounds, x, y).region != regions[button]) return false;
            }
    return true;
}
bool ActiveFits(pulse::ui::MainRenderer& renderer, const pulse::ui::WindowViewModel& vm,
                float width) {
    const auto viewport = renderer.TabStripViewportRect(vm, width);
    for (int i = 0; i < static_cast<int>(vm.tabs.size()); ++i) {
        if (!vm.tabs[static_cast<size_t>(i)].active || vm.tabs[static_cast<size_t>(i)].hidden) continue;
        D2D1_RECT_F tab{};
        return renderer.TabItemRect(vm, width, i, &tab) && tab.left >= viewport.left - 0.1f &&
            tab.right <= viewport.right + 0.1f;
    }
    return true;
}
void GeometryCases(pulse::ui::MainRenderer& renderer) {
    using Hit = pulse::ui::HitTestResult;
    for (const float scale : {1.0f, 1.25f, 1.5f}) {
        renderer.SetScale(scale);
        {
            auto vm = MakeView(2);
            const auto rect = D2D1::RectF(0, 0, 1100 * scale, 720 * scale);
            D2D1_RECT_F tab{};
            const auto close = [&](float inset, float dy) {
                return renderer.HitTest(vm, rect, tab.right - inset * scale,
                    (tab.top + tab.bottom) * 0.5f + dy * scale).region;
            };
            Check(renderer.TabItemRect(vm, rect.right, 1, &tab) &&
                close(33.5f, -13.5f) == Hit::TabClose && close(6.5f, 13.5f) == Hit::TabClose &&
                close(5.5f, 0) == Hit::Tab && close(34.5f, 0) == Hit::Tab &&
                close(20, -14.5f) != Hit::TabClose && close(20, 14.5f) != Hit::TabClose,
                "only the painted 28 DIP close button closes a tab");
            auto& group = vm.sidebar.emplace_back();
            group.id = static_cast<int>(pulse::app::SidebarSectionId::QuickAccess);
            group.items.emplace_back().expandable = true;
            D2D1_RECT_F row{};
            const auto expand = [&](float dx, float dy) {
                return renderer.HitTest(vm, rect, row.right - (17 - dx) * scale,
                    (row.top + row.bottom) * 0.5f + dy * scale).region;
            };
            Check(renderer.SidebarRowRect(vm, rect.right, rect.bottom, group.id, 0, &row) &&
                expand(-12.5f, -12.5f) == Hit::SidebarItemExpand &&
                expand(12.5f, 12.5f) == Hit::SidebarItemExpand &&
                expand(-13.5f, 0) == Hit::SidebarItem && expand(0, 13.5f) != Hit::SidebarItemExpand,
                "sidebar disclosure has a 26 DIP target centered on its icon");
        }
        for (const float width : {240.0f, 480.0f, 640.0f, 1280.0f}) {
            const auto bounds = D2D1::RectF(0, 0, width * scale, 600.0f * scale);
            for (const int count : {1, 6, 24, 72}) {
                auto vm = MakeView(count, count >= 24, count == 72);
                Check(CaptionHits(renderer, vm, bounds, scale), "caption areas win at narrow/wide widths and every DPI");
                Check(ActiveFits(renderer, vm, bounds.right), "active tab fits the shared viewport after a layout change");
                const auto viewport = renderer.TabStripViewportRect(vm, bounds.right);
                Check(viewport.right <= bounds.right - 146.0f * scale + 0.1f &&
                    viewport.left <= viewport.right, "tab viewport stays outside the fixed caption budget");
                const auto active_tab = static_cast<int>(vm.tabs.size()) - 1;
                D2D1_RECT_F active{};
                Check(renderer.TabItemRect(vm, bounds.right, active_tab, &active) &&
                    renderer.HitTest(vm, bounds, (active.left + active.right) * 0.5f,
                        renderer.TitleBarHeight() * 0.5f).index == active_tab,
                    "active tab remains directly hit-testable");
                std::vector<bool> seen(vm.tabs.size(), false);
                std::vector<bool> groups_seen(vm.tab_groups.size(), false);
                auto record_visible = [&] {
                    const auto clip = renderer.TabStripViewportRect(vm, bounds.right);
                    for (int i = 0; i < static_cast<int>(vm.tabs.size()); ++i) {
                        D2D1_RECT_F tab{};
                        if (!renderer.TabItemRect(vm, bounds.right, i, &tab)) continue;
                        const float left = std::max(tab.left, clip.left), right = std::min(tab.right, clip.right);
                        if (right - left < scale) continue;
                        const auto hit = renderer.HitTest(vm, bounds, (left + right) * 0.5f,
                            renderer.TitleBarHeight() * 0.5f);
                        if ((hit.region == Hit::Tab || hit.region == Hit::TabClose) && hit.index == i)
                            seen[static_cast<size_t>(i)] = true;
                    }
                    for (int g = 0; g < static_cast<int>(vm.tab_groups.size()); ++g) {
                        D2D1_RECT_F chip{};
                        if (!renderer.TabGroupChipRect(vm, bounds.right, g, &chip)) continue;
                        const float left = std::max(chip.left, clip.left), right = std::min(chip.right, clip.right);
                        if (right - left < scale) continue;
                        const auto hit = renderer.HitTest(vm, bounds, (left + right) * 0.5f,
                            (chip.top + chip.bottom) * 0.5f);
                        if (hit.region == Hit::TabGroup && hit.index == g) groups_seen[static_cast<size_t>(g)] = true;
                    }
                };
                record_visible();
                for (int step = 0; step < 300 && renderer.ScrollTabStrip(vm, bounds.right, -1); ++step)
                    record_visible();
                for (int step = 0; step < 300 && renderer.ScrollTabStrip(vm, bounds.right, 1); ++step)
                    record_visible();
                bool all_seen = true;
                for (size_t i = 0; i < seen.size(); ++i) if (!vm.tabs[i].hidden && !seen[i]) all_seen = false;
                Check(all_seen, "scrolling reaches every ordinary and pinned tab");
                Check(std::all_of(groups_seen.begin(), groups_seen.end(), [](bool seen_group) { return seen_group; }),
                    "scrolling reaches expanded and collapsed group chips");
                int add_hits = 0;
                for (int x = 0; x < static_cast<int>(bounds.right); ++x)
                    if (renderer.HitTest(vm, bounds, static_cast<float>(x), renderer.TitleBarHeight() * 0.5f).region == Hit::TabNew)
                        ++add_hits;
                Check(add_hits >= static_cast<int>(31.0f * scale), "new-tab button keeps its own clickable budget");
                for (auto& tab : vm.tabs) tab.active = false;
                vm.tabs[0].active = true;
                Check(ActiveFits(renderer, vm, bounds.right), "switching to the first pinned or ordinary tab reveals it");
                vm.tab_drag_index = 0; vm.tab_drag_count = std::min(3, count);
                vm.tab_drop_line = bounds.right - 120.0f * scale;
                Check(CaptionHits(renderer, vm, bounds, scale), "drag indicators cannot steal caption hits");
                Check(!renderer.ScrollTabStrip(vm, bounds.right, 1), "scrolling does not move the drag coordinate system");
                vm.tab_drag_index = -1;
                vm.tab_drop_line = -1;
                vm.tabs[0].x_offset = 1000.0f;
                Check(CaptionHits(renderer, vm, bounds, scale), "animated sibling positions cannot steal caption hits");
            }
        }
    }
    renderer.SetScale(1.0f);
    auto wheel_vm = MakeView(24, true);
    const float wheel_width = 480.0f;
    renderer.ScrollTabStrip(wheel_vm, wheel_width, -1000.0f);
    D2D1_RECT_F before{}, after{};
    renderer.TabItemRect(wheel_vm, wheel_width, 0, &before);
    const auto wheel_viewport = renderer.TabStripViewportRect(wheel_vm, wheel_width);
    const float step = std::max(1.0f, (wheel_viewport.right - wheel_viewport.left) * 0.75f);
    const bool fraction_moved = renderer.ScrollTabStrip(wheel_vm, wheel_width, 0.125f);
    renderer.TabItemRect(wheel_vm, wheel_width, 0, &after);
    Check(fraction_moved && std::abs(before.left - after.left - step * 0.125f) < 0.1f,
        "partial wheel deltas move the strip proportionally without requiring a full notch");
    Check(!renderer.ScrollTabStrip(wheel_vm, wheel_width, 0.0f),
        "a zero wheel delta cannot move the strip");
}

void RailInputCases(pulse::AppState& s, const std::filesystem::path& output) {
    using namespace pulse;
    using Hit = ui::HitTestResult;
    s.appPrefs.vertical_tabs = true;
    for (int i = 0; i < 24; ++i) s.window_tabs.NewTab(app::MakeHomePath());
    s.window_tabs.SwitchTab(0);
    BindCurrentLayout(s);
    auto* tab = ActiveTab(s);
    s.hwndFilterEdit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL, 0, 0, 1, 1,
        s.hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    Check(s.hwndFilterEdit != nullptr, "create native filter EDIT");
    for (float scale : {1.0f, 1.25f}) {
        s.scale = scale;
        s.renderer.SetScale(scale);
        s.compositor.RecreateTextFormats(scale);
        s.renderer.InvalidateTypography();
        for (float dip : {320.0f, 624.0f}) {
            const auto rect = D2D1::RectF(0, 0, dip * scale, 720 * scale);
            SetWindowPos(s.hwnd, nullptr, 0, 0, static_cast<int>(rect.right), static_cast<int>(rect.bottom),
                SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            s.compositor.Resize(static_cast<UINT>(rect.right), static_cast<UINT>(rect.bottom));
            auto vm = BuildVm(s, false);
            const auto hit = [&](D2D1_RECT_F rc) {
                return s.renderer.HitTest(vm, rect, (rc.left + rc.right) / 2, (rc.top + rc.bottom) / 2).region;
            };
            const auto strip = s.renderer.ComputeTabStrip(vm, rect.right);
            Check(strip.scroll_left.top == strip.viewport.bottom && hit(strip.scroll_left) == Hit::None &&
                hit(strip.scroll_right) == Hit::TabScrollRight, "rail starts with only forward paging enabled");
            const auto wheel = [&](D2D1_RECT_F button, int delta, int keys) {
                POINT point{static_cast<LONG>((button.left + button.right) / 2),
                            static_cast<LONG>((button.top + button.bottom) / 2)};
                ClientToScreen(s.hwnd, &point);
                HandleMouseWheel(&s, s.hwnd, WM_MOUSEWHEEL, MAKEWPARAM(keys, delta), MAKELPARAM(point.x, point.y));
                s.renderer.TickSurfaceScroll(ui::AnimationTimeMs() + 2000);
                return s.renderer.ComputeTabStrip(vm, rect.right).scroll_offset;
            };
            const auto mode = tab->EffectiveViewMode();
            Check(wheel(strip.scroll_left, -WHEEL_DELTA, MK_CONTROL) > 0 && !s.viewWheelTab &&
                mode == tab->EffectiveViewMode(), "Ctrl+wheel over disabled paging moves tabs and leaves file view alone");
            Check(hit(strip.scroll_left) == Hit::TabScrollLeft && wheel(strip.scroll_left, WHEEL_DELTA, 0) == 0 &&
                !s.renderer.SurfaceScrollAnimating(), "wheel over enabled paging returns the tab rail to the start");

            const float left = s.renderer.EffectiveSidebarWidth(rect.right);
            const auto layout = [&](float expand) {
                return ui::MakeToolbarLayout(rect.right, scale, s.renderer.ToolbarTop(), s.renderer.Margin(),
                    s.renderer.NewButtonWidthPx(true), left, expand, false, 0, vm.toolbar_order);
            };
            const auto closed = layout(0);
            Check(hit(closed.filter) == Hit::FilterBox && hit(closed.overflow) == Hit::ToolbarMore,
                "collapsed filter and More both accept clicks");
            s.pane->filter_expand = 1;
            s.filterEditing = true;
            const auto bar = layout(1);
            Check(bar.has_overflow && bar.placed_commands.size() < closed.placed_commands.size() &&
                bar.sort.left >= left && bar.group.right <= bar.filter.left,
                "opening the filter moves commands into More and keeps both dropdowns in the toolbar");
            for (bool filled : {false, true}) {
                tab->filter_text = filled ? L"*.txt" : L"";
                SetWindowTextW(s.hwndFilterEdit, tab->filter_text.c_str());
                vm = BuildVm(s, false);
                LayoutFilterEditor(s);
                RECT edit{};
                GetWindowRect(s.hwndFilterEdit, &edit);
                MapWindowPoints(nullptr, s.hwnd, reinterpret_cast<POINT*>(&edit), 2);
                const auto clear = s.renderer.FilterClearRect(rect, 1);
                Check(edit.right - edit.left >= 40 * scale && edit.left >= bar.filter.left + 33 * scale &&
                    edit.right <= bar.filter.right && (!filled || edit.right < clear.left) &&
                    hit(clear) == (filled ? Hit::FilterClear : Hit::FilterBox) && hit(bar.overflow) == Hit::ToolbarMore,
                    "native filter EDIT leaves the clear target and More accessible before and after input");
            }
            s.filterEditing = false;
            vm = BuildVm(s, false);
            s.compositor.Dc()->BeginDraw();
            s.renderer.Render(vm, rect, ui::MakeTheme(scale > 1, ui::HexColor(0x0078D4)));
            const auto file = L"filter-" + std::to_wstring(static_cast<int>(dip)) + L"-" +
                std::to_wstring(static_cast<int>(scale * 100)) + L".png";
            Check(SUCCEEDED(s.compositor.Dc()->EndDraw()) && s.compositor.SaveSnapshot((output / file).c_str()),
                "save expanded filter and rail paging controls");
            tab->filter_text.clear();
            s.pane->filter_expand = 0;
        }
    }
    if (s.hwndFilterEdit) DestroyWindow(s.hwndFilterEdit);
    s.hwndFilterEdit = nullptr;
}

void VerticalTabs() {
    using namespace pulse;
    using Hit = ui::HitTestResult;
    const auto output = std::filesystem::absolute(L"bench_data/vertical-tabs");
    std::filesystem::create_directories(output);
    storage::OverrideDefaultRootForTesting((output / L"profile").wstring());
    auto owned = std::make_unique<AppState>();
    auto& s = *owned;
    s.isolatedTest = s.shot.active = true;
    s.appPrefs.persist = s.places.persist = s.ctxMenuPrefs.persist = s.searchHistory.persist = false;
    s.hwnd = CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"Vertical tabs", WS_POPUP,
        -30000, -30000, 1100, 720, nullptr, nullptr, nullptr, nullptr);
    if (!s.hwnd || !s.compositor.Init(s.hwnd)) {
        Check(false, "vertical tab compositor initialized");
        if (s.hwnd) DestroyWindow(s.hwnd);
        return;
    }
    s.scale = 1.0f;
    s.compositor.RecreateTextFormats(s.scale);
    s.renderer.SetCompositor(&s.compositor);
    s.renderer.SetScale(s.scale);
    if (!s.compositor.TextFormat() || !s.compositor.TabFormat() || !s.compositor.IconFormat()) {
        Check(false, "initialize text formats before rendering the settings page");
        s.renderer.SetCompositor(nullptr);
        DestroyWindow(s.hwnd);
        s.hwnd = nullptr;
        return;
    }
    s.settings.BindUi(s.appPrefs, s.ctxMenuPrefs, s.index, s.networkIndex, {});
    Check(!s.appPrefs.vertical_tabs, "horizontal by default");
    s.settings.ToggleUi(49);
    app::AppPrefs restored;
    Check(restored.FromJson(s.appPrefs.ToJson()) && restored.vertical_tabs,
        "vertical preference round trips through the settings controller");
    for (int i = 0; i < 4; ++i) s.window_tabs.NewTab(app::MakeHomePath());
    s.window_tabs.SwitchTab(0);
    BindCurrentLayout(s);
    const auto initial = BuildVm(s, false);
    const float width = static_cast<float>(s.compositor.Width());
    D2D1_RECT_F first{};
    Check(s.renderer.VerticalTabs() && s.renderer.TabItemRect(initial, width, 0, &first),
        "production model configures vertical geometry");
    const auto* moved = s.window_tabs.items.front().get();
    const LONG y = static_cast<LONG>((first.top + first.bottom) * 0.5f);
    s.tabDrag = {.pending = true, .index = 0, .press = {30, y}};
    UpdateTabDrag(s, 30, y + 5);
    UpdateTabDrag(s, 30, y + 38);
    CommitTabDrag(s);
    CancelTabDrag(s);
    Check(s.window_tabs.items[1].get() == moved && s.window_tabs.active == 1,
        "vertical drag reorders by Y and preserves active identity");
    const auto target = app::TabShortcutTarget(s.window_tabs, false);
    Check(target && *target == 2, "keyboard traversal follows reordered tabs");
    if (target) SwitchTab(s, *target);
    D2D1_RECT_F third{};
    auto vm = BuildVm(s, false);
    const auto bounds = D2D1::RectF(0, 0, width, static_cast<float>(s.compositor.Height()));
    const bool found = s.renderer.TabItemRect(vm, width, 2, &third);
    const auto hit = s.renderer.HitTest(vm, bounds, third.right - 12, third.top + 16);
    Check(found && hit.region == Hit::TabClose && hit.index == 2, "close targets the visible row");
    const auto button = MAKELPARAM(static_cast<int>(third.right - 12), static_cast<int>(third.top + 16));
    const auto body = MAKELPARAM(static_cast<int>(third.left + 18), static_cast<int>(third.top + 16));
    const auto press = [&] { HandleLButtonDown(&s, s.hwnd, WM_LBUTTONDOWN, MK_LBUTTON, button); };
    const auto release = [&] { HandleLButtonUp(&s, s.hwnd, WM_LBUTTONUP, 0, button); };
    press();
    Check(s.window_tabs.items.size() == 4 && s.tabClosePressed == s.window_tabs.items[2].get() &&
        GetCapture() == s.hwnd, "close press captures without removing the tab");
    HandleMouseMove(&s, s.hwnd, WM_MOUSEMOVE, MK_LBUTTON, body);
    release();
    Check(s.window_tabs.items.size() == 4 && !s.tabClosePressed && GetCapture() != s.hwnd,
        "leaving the close button cancels even when release returns to the button");
    press();
    HandleLButtonUp(&s, s.hwnd, WM_LBUTTONUP, 0, body);
    Check(s.window_tabs.items.size() == 4, "release outside cancels without a final mouse move");
    press();
    ReleaseCapture();
    HandleCaptureChanged(&s, s.hwnd, WM_CAPTURECHANGED, 0, 0);
    Check(!s.tabClosePressed, "losing capture clears the close press");
    release();
    Check(s.window_tabs.items.size() == 4, "late release after capture loss is harmless");
    press();
    std::swap(s.window_tabs.items[2], s.window_tabs.items[3]);
    release();
    Check(s.window_tabs.items.size() == 4, "a replacement tab in the same slot cannot be closed");
    if (s.window_tabs.items.size() == 4) std::swap(s.window_tabs.items[2], s.window_tabs.items[3]);
    press();
    release();
    Check(s.window_tabs.items.size() == 3, "vertical close removes only the requested tab");
    s.window_tabs.NewTab(app::MakeSettingsPath(app::SettingsController::PageName(7)));
    s.settings.SelectPage(7);
    BindCurrentLayout(s);
    vm = BuildVm(s, false);
    D2D1_RECT_F survivor{}, added{};
    Check(s.renderer.TabItemRect(vm, width, 2, &survivor) &&
        s.renderer.TabItemRect(vm, width, 3, &added) && survivor.bottom <= added.top,
        "opening a tab immediately after closing another keeps their rows distinct");
    const auto controls = s.renderer.SettingsControls(vm, bounds);
    const auto toggle = std::find_if(controls.begin(), controls.end(), [](const auto& control) {
        return control.region == Hit::SettingsToggle && control.index == 49;
    });
    Check(toggle != controls.end() && vm.vertical_tabs && vm.settings_page == 7,
        "vertical toggle appears in keyboard navigation on Tabs and windows");
    if (toggle != controls.end()) {
        const auto rc = toggle->control_bounds;
        const auto pointer = s.renderer.HitTest(vm, bounds, (rc.left + rc.right) / 2, (rc.top + rc.bottom) / 2);
        Check(pointer.region == Hit::SettingsToggle && pointer.index == toggle->index,
            "vertical toggle pointer and keyboard target agree");
    }
    s.compositor.Dc()->BeginDraw();
    s.renderer.Render(vm, bounds, ui::MakeTheme(false, ui::HexColor(0x0078D4)));
    Check(SUCCEEDED(s.compositor.Dc()->EndDraw()), "render production vertical setting");
    Check(s.compositor.SaveSnapshot((output / L"settings.png").c_str()), "save production vertical setting");
    s.settings.ToggleUi(49);
    vm = BuildVm(s, false);
    Check(!s.renderer.VerticalTabs() && s.renderer.TabItemRect(vm, width, 0, &first) &&
        first.bottom <= s.renderer.TitleBarHeight(), "turning off restores horizontal geometry");

    s.renderer.ReleaseHiddenWindowResources();
    SetWindowLongPtrW(s.hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&s));
    s.hwndAddressEdit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL, 0, 0, 1, 1,
        s.hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    Check(s.hwndAddressEdit != nullptr, "create native caption EDIT");
    for (const float scale : {1.0f, 1.25f}) {
        s.scale = scale;
        s.compositor.RecreateTextFormats(scale);
        s.renderer.SetScale(scale);
        s.renderer.InvalidateTypography();
        for (const float dip : {320.0f, 480.0f, 960.0f, 1100.0f, 2118.0f}) {
            const auto rect = D2D1::RectF(0, 0, dip * scale, 720 * scale);
            SetWindowPos(s.hwnd, nullptr, 0, 0, static_cast<int>(rect.right), static_cast<int>(rect.bottom),
                SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            s.compositor.Resize(static_cast<UINT>(rect.right), static_cast<UINT>(rect.bottom));
            const bool rail = dip < 1000;
            for (const bool dark : {false, true}) {
                l10n::SetLanguage(dark ? L"en-US" : L"zh-CN");
                auto view = MakeView(24, true, true);
                view.dark = dark;
                s.renderer.SetVerticalTabs(view, rect.bottom);
                const auto normal_sidebar = s.renderer.SidebarRect(rect.right, rect.bottom);
                const auto normal_content = s.renderer.ContentRect(rect.right, rect.bottom);
                view.vertical_tabs = true;
                view.tabs.back().active = false;
                view.tabs[3].active = true;
                s.renderer.SetVerticalTabs(view, rect.bottom);
                using Splitter = AppState::SidebarSplitter;
                const int edge = static_cast<int>(s.renderer.VerticalTabsWidth(rect.right));
                Check(SidebarResizeHit(s, edge, 100) == (rail ? Splitter::None : Splitter::Tabs) &&
                    SidebarResizeHit(s, edge, 10) == Splitter::None &&
                    SidebarResizeHit(s, edge, static_cast<int>(rect.bottom) - 5) == Splitter::None,
                    "only the expanded tab divider below the caption and above status is draggable");
                if (!rail && dark) {
                    const auto navigation = s.renderer.NavigationWidth(rect.right);
                    auto pointer = [&](UINT message, int x) {
                        return HandleSidebarResize(&s, s.hwnd, message, MAKELPARAM(x, 100));
                    };
                    const int resized = static_cast<int>(256 * scale);
                    Check(pointer(WM_LBUTTONDOWN, edge - 2) && pointer(WM_MOUSEMOVE, 5000) &&
                        s.renderer.VerticalTabsWidth(rect.right) <= (dip - 800) * scale &&
                        pointer(WM_MOUSEMOVE, 0) && s.renderer.VerticalTabsWidth(rect.right) == ui::kSidebarMinWidthDip * scale &&
                        pointer(WM_MOUSEMOVE, resized) && pointer(WM_LBUTTONUP, resized) &&
                        !pointer(WM_MOUSEMOVE, 100) && GetCapture() != s.hwnd &&
                        s.renderer.VerticalTabsWidth(rect.right) == resized &&
                        s.renderer.NavigationWidth(rect.right) == navigation &&
                        SidebarResizeHit(s, resized + static_cast<int>(navigation), 100) == Splitter::Navigation &&
                        restored.FromJson(s.appPrefs.ToJson()) && restored.vertical_tabs_width == 256,
                        "tab splitter clamps, reverses, releases and saves independently in DIPs");
                }
                const auto strip = s.renderer.ComputeTabStrip(view, rect.right);
                const auto sidebar = s.renderer.SidebarRect(rect.right, rect.bottom);
                const auto content = s.renderer.ContentRect(rect.right, rect.bottom);
                const auto tray = s.renderer.StagingTrayRect(view, rect.right, rect.bottom);
                Check(strip.scroll_max > 0 && strip.viewport.right <= sidebar.left &&
                    sidebar.top == normal_sidebar.top && sidebar.bottom == normal_sidebar.bottom &&
                    tray.left >= sidebar.left && tray.right > tray.left && tray.right <= sidebar.right &&
                    strip.scroll_right.bottom <= rect.bottom - 28 * scale &&
                    CaptionHits(s.renderer, view, rect, scale),
                    "tab column leaves the navigation list, staging tray and caption controls intact");
                auto center = [&](D2D1_RECT_F rc) {
                    return s.renderer.HitTest(view, rect, (rc.left + rc.right) / 2, (rc.top + rc.bottom) / 2);
                };
                Check(center(s.renderer.SidebarHomeRect(rect.right)).region == Hit::HomeButton &&
                    center(s.renderer.SidebarSettingsRect(rect.right, rect.bottom)).region == Hit::SettingsButton,
                    "Home and Settings remain in their own column");
                const auto nav = s.renderer.NavigationBar(rect.right);
                Check(content.top == normal_content.top - 44 * scale &&
                    nav.address.left >= sidebar.left && nav.address.right > nav.address.left &&
                    nav.operations.right <= rect.right - 138 * scale &&
                    nav.address.bottom <= s.renderer.TitleBarHeight() &&
                    center(nav.search).region == Hit::AddressSearch &&
                    center(nav.operations).region == Hit::OperationCenter,
                    "caption navigation frees one full row above the file pane");
                const auto commands = ui::MakeToolbarLayout(rect.right, scale, s.renderer.ToolbarTop(),
                    s.renderer.Margin(), 32 * scale, sidebar.right);
                Check(commands.overflow.top >= s.renderer.TitleBarHeight() &&
                    commands.overflow.bottom < content.top && center(commands.overflow).region == Hit::ToolbarMore,
                    "command row moved with drawing, menu anchor and pointer hit");
                s.hitTestVm = view;
                s.hitTestVmWidth = s.compositor.Width();
                s.hitTestVmHeight = s.compositor.Height();
                s.hitTestVmValid = true;
                auto frame_hit = [&](float x, float y) {
                    POINT point{static_cast<LONG>(x), static_cast<LONG>(y)};
                    ClientToScreen(s.hwnd, &point);
                    return WndProcImpl(s.hwnd, WM_NCHITTEST, 0, MAKELPARAM(point.x, point.y));
                };
                const auto home = s.renderer.SidebarHomeRect(rect.right);
                const auto back = nav.navigation.front();
                const float home_center = (std::min)(home.left + 18 * scale, (home.left + home.right) * 0.5f);
                if (dip >= 480) {
                    Check(back.right > back.left && std::abs((back.left + back.right) * 0.5f - home_center) < 0.1f &&
                        center(back).region == Hit::NavBack, "Back is centred over the Home icon and clickable");
                }
                const float minimize_left = rect.right - 138 * scale;
                const float gap = minimize_left - nav.operations.right;
                Check((dip < 480 ? gap > 0 && nav.address.right - nav.address.left >= 60 * scale :
                    std::abs(gap - 46 * scale) < 0.1f), "right caption gap reserves one button when space permits");
                Check(frame_hit(nav.operations.right + gap * 0.5f, 24 * scale) == HTCAPTION &&
                    frame_hit(nav.address.left + 4 * scale, 24 * scale) == HTCLIENT &&
                    frame_hit(nav.search.left + 4 * scale, 24 * scale) == HTCLIENT,
                    "window drags from the caption gap and keeps both fields interactive");
                s.addressPathAnimation = s.addressSearchAnimation = 1.0f;
                for (const bool search : {false, true}) {
                    view.address_editing = true;
                    view.address_searching = s.addressSearching = search;
                    const auto field = search ? ui::LayoutAddressSearch(nav.expanded_search, scale).input : nav.address;
                    LayoutAddressEditor(s);
                    RECT edit{};
                    GetWindowRect(s.hwndAddressEdit, &edit);
                    MapWindowPoints(nullptr, s.hwnd, reinterpret_cast<POINT*>(&edit), 2);
                    Check(edit.left >= field.left - 1 && edit.right <= field.right + 1 &&
                        edit.top >= field.top - 1 && edit.bottom <= field.bottom + 1 &&
                        edit.right > edit.left && center(field).region == (search ? Hit::AddressSearchInput : Hit::AddressBar),
                        "native path and search EDIT stay inside caption fields");
                }
                s.addressSearching = view.address_searching = view.address_editing = false;
                D2D1_RECT_F chip{}, row{};
                Check(s.renderer.TabGroupChipRect(view, rect.right, 0, &chip) && center(chip).region == Hit::TabGroup &&
                    s.renderer.TabItemRect(view, rect.right, 3, &row) && center(row).index == 3 &&
                    center(strip.new_button).region == Hit::TabNew && center(strip.scroll_right).region == Hit::TabScrollRight,
                    "group, active row, new tab and overflow use their drawn rectangles");
                Check(s.renderer.HitTest(view, rect, row.right - 8 * scale, row.top + 12 * scale).region ==
                    (rail ? Hit::Tab : Hit::TabClose), "icon rail has no invisible close target");
                s.compositor.Dc()->BeginDraw();
                s.renderer.Render(view, rect, ui::MakeTheme(dark, ui::HexColor(0x0078D4)));
                Check(SUCCEEDED(s.compositor.Dc()->EndDraw()), "render vertical tab fixture");
                const auto name = std::to_wstring(static_cast<int>(dip)) + L"-" +
                    std::to_wstring(static_cast<int>(scale * 100)) + (dark ? L"-dark.png" : L"-light.png");
                Check(s.compositor.SaveSnapshot((output / name).c_str()), "save vertical tab fixture");
                s.renderer.SetVerticalTabsWidthDip(0);
            }
        }
    }
    SetWindowLongPtrW(s.hwnd, GWLP_USERDATA, 0);
    if (s.hwndAddressEdit) DestroyWindow(s.hwndAddressEdit);
    s.hwndAddressEdit = nullptr;
    RailInputCases(s, output);
    s.renderer.SetCompositor(nullptr);
    DestroyWindow(s.hwnd);
    s.hwnd = nullptr;
}
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    using namespace pulse;
    if (argc == 2 && std::strcmp(argv[1], "--surface-scroll") == 0)
        return ui::SurfaceScrollUiTest::Run();
    if (argc == 2 && std::strcmp(argv[1], "--preview-text-ranges") == 0) {
        ui::ComPtr<IDWriteFactory> factory;
        const HRESULT created = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,
            __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&factory));
        Check(SUCCEEDED(created), "create DirectWrite factory for text hit range regression");
        if (FAILED(created)) return 1;
        ui::ComPtr<IDWriteTextFormat> format;
        factory->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 14.0f, L"en-US", &format);
        Check(format.get() != nullptr, "create hit range font");
        if (!format.get()) return 1;
        std::wstring text;
        for (int line = 0; line < 140; ++line) text += L"line\n";
        ui::ComPtr<IDWriteTextLayout> layout;
        factory->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()), format.get(),
            300.0f, 10000.0f, &layout);
        Check(layout.get() != nullptr, "create multiline hit range layout");
        if (!layout.get()) return 1;
        const auto ranges = ui::TextHitRanges(layout.get(), 0, static_cast<UINT32>(text.size()), 7, 11);
        Check(ranges.size() > 96 && ranges.back().textPosition >= 139 * 5 &&
            ranges.back().top > ranges.front().top,
            "selection spanning more than 96 lines retains final line highlight");
        Check(ui::TextHitRanges(layout.get(), 0, 4, 0, 0).size() == 1,
            "short selection retains single hit range");
        Check(ui::TextHitRanges(layout.get(), 0, 0, 0, 0).empty() &&
            ui::TextHitRanges(nullptr, 0, 4, 0, 0).empty(), "empty and missing layout are safe");
        return failures ? 1 : 0;
    }
    OleInitialize(nullptr);
    l10n::Initialize(GetModuleHandleW(nullptr), L"zh-CN");
    if (argc == 2 && std::strcmp(argv[1], "--vertical-tabs") == 0) {
        VerticalTabs();
        OleUninitialize();
        return failures ? 1 : 0;
    }
    ui::MainRenderer renderer;
    if (argc == 2 && std::strcmp(argv[1], "--details-panel") == 0) {
        renderer.SetDetailsPanelVisible(true);
        renderer.SetSidebarWidthDip(224.0f);
        renderer.SetDetailsPanelWidth(900.0f);
        for (const float scale : {1.0f, 1.25f, 1.5f, 2.0f}) {
            renderer.SetScale(scale);
            for (const float width : {1600.0f, 1000.0f, 1600.0f}) {
                const float w = width * scale, h = 720.0f * scale;
                const auto panel = renderer.DetailsPanelRect(w, h);
                const auto content = renderer.ContentRect(w, h);
                Check(std::abs(panel.left - content.right - renderer.Margin()) < 0.01f,
                    "details drawing and hit bounds match the width reserved beside the list");
                Check(std::abs((panel.right - panel.left) / scale -
                    (width == 1000.0f ? renderer.DetailsMaxWidthDip(w) : 900.0f)) < 0.01f,
                    "narrowing caps details width and widening restores the preferred width");
            }
            Check(renderer.DetailsPanelWidth(999.0f * scale) == 0.0f &&
                renderer.DetailsPanelRect(999.0f * scale, 720.0f * scale).right == 0.0f,
                "details panel and reserved space disappear together below the visibility threshold");
            ui::WindowViewModel vm;
            vm.details.has_selection = true;
            vm.details.multi_count = 1;
            vm.details.preview_enabled = false;
            vm.details.preview_expansion = 0.0f;
            const float off = renderer.DetailsContentHeightDip(vm, 1600 * scale, 720 * scale);
            vm.details.preview_expansion = 1.0f;
            Check(off > 0.0f && std::abs(off -
                renderer.DetailsContentHeightDip(vm, 1600 * scale, 720 * scale)) < 0.01f,
                "disabled preview contributes no height regardless of saved expansion");
            vm.details.preview_enabled = true;
            Check(renderer.DetailsContentHeightDip(vm, 1600 * scale, 720 * scale) > off,
                "enabling preview restores its contribution to scroll content height");
        }
        OleUninitialize();
        return failures == 0 ? 0 : 1;
    }
    GeometryCases(renderer);
    if (argc == 2 && std::strcmp(argv[1], "--geometry-only") == 0) {
        std::printf("titlebar geometry: %d failures\n", failures);
        OleUninitialize();
        return failures == 0 ? 0 : 1;
    }
    Check(true, "geometry cases completed; initializing the visual compositor");
    HWND window = CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"titlebar fixture", WS_OVERLAPPEDWINDOW,
        -30000, -30000, 960, 600, nullptr, nullptr, nullptr, nullptr);
    ui::Compositor compositor;
    if (!window || !compositor.Init(window)) { Check(false, "visual fixture initializes compositor"); return 2; }
    renderer.SetCompositor(&compositor);
    GeometryCases(renderer);
    const auto output = std::filesystem::absolute(L"bench_data/titlebar-layout");
    std::filesystem::create_directories(output);
    for (const float scale : {1.0f, 1.25f, 1.5f}) {
        renderer.SetScale(scale);
        compositor.RecreateTextFormats(scale);
        for (const float width : {480.0f, 960.0f}) {
            compositor.Resize(static_cast<UINT>(width * scale), static_cast<UINT>(420.0f * scale));
            const auto bounds = D2D1::RectF(0, 0, width * scale, 420.0f * scale);
            for (const bool dark : {false, true}) {
                auto vm = MakeView(24, true);
                vm.dark = dark;
                for (const int active : {1, 7, 23}) {
                    for (auto& tab : vm.tabs) tab.active = false;
                    vm.tabs[static_cast<size_t>(active)].active = true;
                    Check(ActiveFits(renderer, vm, bounds.right), "visual example keeps active pinned/group/last tab visible");
                    compositor.Dc()->BeginDraw();
                    renderer.Render(vm, bounds, ui::MakeTheme(dark, ui::HexColor(0x0078D4)));
                    Check(SUCCEEDED(compositor.Dc()->EndDraw()), "titlebar example renders directly to the snapshot buffer");
                    const auto name = std::to_wstring(static_cast<int>(width)) + L"-" +
                        std::to_wstring(static_cast<int>(scale * 100)) + (dark ? L"-dark-" : L"-light-") +
                        std::to_wstring(active) + L".png";
                    Check(compositor.SaveSnapshot((output / name).c_str()), "titlebar visual evidence saved before Present");
                }
            }
        }
    }
    renderer.SetCompositor(nullptr);
    compositor.Shutdown();
    DestroyWindow(window);
    OleUninitialize();
    std::printf("titlebar layout: %d failures\n", failures);
    return failures == 0 ? 0 : 1;
}

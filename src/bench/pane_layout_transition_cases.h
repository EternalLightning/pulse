// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "../app/app_internal.h"
#include "../app/app_input.h"
#include "../ui/animation_clock.h"

inline int pulse::ui::ItemReflowUiTest::RunPaneLayoutTransition() {
    int failures = 0;
    const auto check = [&](bool passed, const char* label) {
        std::printf("[%s] %s\n", passed ? "PASS" : "FAIL", label);
        failures += !passed;
    };
    auto owned = std::make_unique<AppState>();
    auto& s = *owned;
    s.isolatedTest = true;
    s.appPrefs.persist = s.places.persist = s.ctxMenuPrefs.persist = false;
    s.showDetailsPanel = false;
    s.hwnd = CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"Pane layout transition fixture",
        WS_POPUP, -30000, -30000, 1100, 820, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!s.hwnd || !s.compositor.Init(s.hwnd)) {
        check(false, "initialize pane layout transition compositor");
        if (s.hwnd) DestroyWindow(s.hwnd);
        s.hwnd = nullptr;
        return 1;
    }
    s.compositor.RecreateTextFormats(1.0f);
    auto& renderer = s.renderer;
    renderer.SetCompositor(&s.compositor);
    renderer.SetDetailsPanelVisible(false);
    s.window_tabs.EnsureDefault();
    s.pane = s.window_tabs.Active()->FocusedPane();
    while (Panes(s).size() < 4) Panes(s).push_back(std::make_unique<app::Pane>());
    for (size_t i = 0; i < Panes(s).size(); ++i) {
        auto& tab = *Panes(s)[i]->ActiveTab();
        tab.current_path = L"C:\\pulse-layout-fixture-" + std::to_wstring(i + 1);
        tab.SetSnapshot(std::make_shared<const std::vector<fs::DirEntry>>());
        tab.loading = false;
    }

    const auto bounds = D2D1::RectF(0, 0, static_cast<float>(s.compositor.Width()),
        static_cast<float>(s.compositor.Height()));
    const auto content = renderer.ContentRect(bounds.right, bounds.bottom);
    const RECT crop{static_cast<LONG>(std::ceil(content.left)) + 4,
        static_cast<LONG>(std::ceil(content.top)) + 4,
        static_cast<LONG>(content.right) - 4, static_cast<LONG>(content.bottom) - 4};
    const auto theme = MakeTheme(false, HexColor(0x0078D4));
    const auto frame = [&](uint64_t now, bool animate = true, bool high_contrast = false) {
        const HighContrastFrameScope contrast(high_contrast);
        renderer.motion_enabled_ = animate;
        renderer.surface_animating_ = false;
        renderer.settings_switch_now_ = now;
        ++renderer.settings_switch_frame_;
        auto* dc = s.compositor.Dc();
        dc->BeginDraw();
        dc->Clear(theme.bg);
        renderer.UpdateBrushes(theme);
        renderer.painter_.BeginFrame(theme, high_contrast);
        ThumbnailCache::FrameScope thumbnails(renderer.thumbnail_cache_);
        renderer.DrawPane(BuildVm(s, false), bounds, theme);
        if (FAILED(dc->EndDraw())) return std::vector<uint32_t>{};
        return ReadScrollPixels(s.compositor, crop);
    };

    uint64_t now = 1000;
    const auto single_pixels = frame(now);
    DispatchMenuCommand(s, app::CmdLayoutTwoVertical);
    const auto& opening = HitTestVm(s);
    check(opening.pane_slots.size() == 2 && opening.splitters.size() == 1 &&
        opening.splitters.front().vertical, "opening a left-right split updates hit geometry immediately");
    const auto opening_start = frame(now + 10);
    check(!opening_start.empty() && opening_start == single_pixels && renderer.SurfaceAnimating(),
        "opening starts from a settled single pane and requests another frame");
    const auto opening_middle = frame(now + 90);
    check(!opening_middle.empty() && opening_middle != opening_start && renderer.pane_layout_surface_.pending,
        "opening produces a distinct intermediate frame");
    DispatchMenuCommand(s, app::CmdLayoutSingle);
    check(frame(now + 90) == opening_middle && renderer.pane_layout_surface_.pending,
        "reversing an opening starts from the current composed frame");
    frame(now + 300);
    DispatchMenuCommand(s, app::CmdLayoutTwoVertical);
    frame(now + 310);
    const auto opening_settled = frame(now + 520);
    const bool opening_idle = !renderer.SurfaceAnimating();
    check(!opening_settled.empty() && opening_settled != opening_middle &&
        opening_settled == frame(now + 530, false) && opening_idle,
        "opening reaches the direct split drawing and stops scheduling frames");
    now += 600;
    for (const int command : {app::CmdLayoutTwoVertical, app::CmdLayoutTwoHorizontal, app::CmdLayoutThree,
            app::CmdLayoutFourGrid}) {
        DispatchMenuCommand(s, command);
        frame(now);
        now += 210;
        const auto split_pixels = frame(now);
        if (command == app::CmdLayoutThree)
            check(HitTestVm(s).tabs.front().title.ends_with(L" (3)"), "three-pane layout updates the tab label");
        const auto divider = HitTestVm(s).splitters.front().hit_rect;
        DispatchMenuCommand(s, app::CmdLayoutSingle);
        const auto& single = HitTestVm(s);
        if (command == app::CmdLayoutThree)
            check(!single.tabs.front().title.ends_with(L" (3)"), "switching back to one pane clears the count");
        const auto hit = renderer.HitTest(single, bounds,
            (divider.left + divider.right) / 2, (divider.top + divider.bottom) / 2);
        check(single.pane_slots.size() == 1 && single.splitters.empty() && s.splitterNodes.empty() &&
            hit.pane_index == 0 && hit.region != HitTestResult::Splitter,
            "single-pane command updates hit geometry immediately");
        const auto start = frame(now + 10);
        check(!start.empty() && start == split_pixels && renderer.SurfaceAnimating(),
            "collapse starts from the painted split and requests another frame");
        const auto middle = frame(now + 30);
        check(!middle.empty() && middle != start && renderer.pane_layout_surface_.pending,
            "collapse produces a distinct intermediate frame");
        DispatchMenuCommand(s, command);
        const auto reversed = frame(now + 30);
        check(reversed == middle && renderer.pane_layout_surface_.pending,
            "rapid reversal starts from the current composed frame");
        DispatchMenuCommand(s, app::CmdLayoutSingle);
        frame(now + 45);
        const auto settled = frame(now + 250);
        const bool idle = !renderer.SurfaceAnimating() && !renderer.pane_layout_surface_.pending;
        check(!settled.empty() && settled != middle && settled == frame(now + 260, false) && idle,
            "collapse reaches the direct single-pane drawing and stops scheduling frames");
        now += 300;
    }

    for (bool high_contrast : {false, true}) {
        frame(now);
        DispatchMenuCommand(s, app::CmdLayoutTwoVertical);
        const auto opened = frame(now + 10, high_contrast, high_contrast);
        check(!opened.empty() && !renderer.pane_layout_surface_.pending &&
            !renderer.pane_layout_surface_.HasCurrent(),
            high_contrast ? "high contrast opens a split directly" : "disabled motion opens a split directly");
        frame(now + 20);
        DispatchMenuCommand(s, app::CmdLayoutSingle);
        const auto pixels = frame(now + 30, high_contrast, high_contrast);
        check(!pixels.empty() && !renderer.pane_layout_surface_.pending &&
            !renderer.pane_layout_surface_.HasCurrent(),
            high_contrast ? "high contrast applies the layout directly" : "disabled motion applies the layout directly");
        now += 100;
    }
    DispatchMenuCommand(s, app::CmdLayoutTwoVertical);
    frame(now);
    s.renameIndex = 0;
    DispatchMenuCommand(s, app::CmdLayoutSingle);
    const auto editing = frame(now + 10);
    check(!editing.empty() && !renderer.pane_layout_surface_.HasCurrent(),
        "an active rename field uses the new layout immediately");
    s.renameIndex = -1;

    DispatchMenuCommand(s, app::CmdLayoutThree);
    const auto before_hide = frame(now + 100);
    const bool captured = s.compositor.CaptureFrame();
    renderer.ReleaseHiddenWindowResources();
    check(captured && !s.compositor.FrameCopy() && !renderer.pane_layout_surface_.HasCurrent() &&
        !renderer.SurfaceAnimating(), "hidden window releases its captured frame and pane transitions");
    check(!before_hide.empty() && before_hide == frame(now + 200) && !renderer.SurfaceAnimating(),
        "the first frame after showing restores the current layout without replaying old animation");

    DispatchMenuCommand(s, app::CmdLayoutSingle);
    auto& grouped_tab = *ActiveTab(s);
    std::vector<fs::DirEntry> grouped_entries(3);
    grouped_entries[0].name = L"example.jpg";
    grouped_entries[1].name = L"first.txt";
    grouped_entries[2].name = L"second.txt";
    grouped_tab.SetSnapshot(std::make_shared<const std::vector<fs::DirEntry>>(std::move(grouped_entries)));
    DispatchMenuCommand(s, app::CmdGroupType);
    const auto expanded = frame(now + 450, false);
    wchar_t snapshot_root[MAX_PATH]{};
    const DWORD snapshot_root_size = GetEnvironmentVariableW(L"PULSE_TEST_FIXTURE_ROOT", snapshot_root, MAX_PATH);
    const auto capture_group_frame = [&](const wchar_t* name) {
        if (snapshot_root_size && snapshot_root_size < MAX_PATH)
            check(WriteAnimationSnapshot(s.compositor, std::filesystem::path(snapshot_root) / name),
                "save grouped details screenshot");
    };
    capture_group_frame(L"groups-expanded.png");
    const auto group_vm = BuildVm(s, false);
    const auto headers = group_vm.pane.date_groups;
    const auto list = renderer.PaneListRect(group_vm.pane, FocusedPaneRect(s));
    const auto expanded_layout = renderer.MakeFileLayout(group_vm.pane, list, 0.0f, 0.0f);
    const auto first_header = expanded_layout.GroupHeaderRect(0);
    const auto divider_point = POINT{static_cast<LONG>(first_header.right - 4.0f),
        static_cast<LONG>((first_header.top + first_header.bottom) * 0.5f)};
    const auto first_hit = renderer.HitTest(group_vm, bounds,
        static_cast<float>(divider_point.x), static_cast<float>(divider_point.y));
    check(headers && headers->size() == 2 && first_hit.region == HitTestResult::FileGroupHeader && first_hit.index == 0,
        "file group divider at the far end of the header is clickable");
    const LPARAM divider_click = MAKELPARAM(divider_point.x, divider_point.y);
    DispatchMenuCommand(s, app::CmdSelectAll);
    HandleLButtonDown(&s, s.hwnd, WM_LBUTTONDOWN, MK_LBUTTON, divider_click);
    HandleLButtonUp(&s, s.hwnd, WM_LBUTTONUP, 0, divider_click);
    const auto mixed = BuildVm(s, false);
    check(mixed.pane.file_group_positions && mixed.pane.file_group_positions->any_collapsed &&
        mixed.pane.file_group_positions->any_expanded && !mixed.pane.file_group_positions->animating &&
        mixed.pane.EntryCount() < 3 && mixed.pane.EntryCount() > 0 &&
        grouped_tab.SelectedCount() == static_cast<int>(mixed.pane.EntryCount()),
        "clicking a divider snaps only that group with animations disabled and preserves other selections");
    const auto first_visible_name = renderer.MakeFileLayout(mixed.pane, list, 0.0f, 0.0f).NameRect(0);
    check(renderer.PointInItemName(mixed.pane, FocusedPaneRect(s), mixed.pane.SourceIndex(0),
        first_visible_name.left + 2.0f, (first_visible_name.top + first_visible_name.bottom) * 0.5f),
        "file name hit follows the visible group after the first group collapses");
    HandleLButtonDblClk(&s, s.hwnd, WM_LBUTTONDBLCLK, MK_LBUTTON, divider_click);
    HandleLButtonUp(&s, s.hwnd, WM_LBUTTONUP, 0, divider_click);
    check(BuildVm(s, false).pane.EntryCount() == 3, "a rapid second press on the divider reopens its own group");

    grouped_tab.SelectOnly(1);
    renderer.motion_enabled_ = true;
    DispatchMenuCommand(s, app::CmdCollapseFileGroups);
    const uint64_t closing = AnimationTimeMs();
    const bool closing_pending = grouped_tab.file_groups.Tick(closing + 50, true);
    const auto closing_pixels = frame(now + 490);
    capture_group_frame(L"groups-collapsing.png");
    grouped_tab.file_groups.Tick(closing + 250, true);
    const auto collapsed = frame(now + 500, false);
    check(closing_pending && !closing_pixels.empty() && closing_pixels != collapsed && closing_pixels != expanded,
        "collapse-all draws a distinct intermediate frame before settling");
    check(headers && headers->size() == 2 && HitTestVm(s).pane.EntryCount() == 0 &&
        grouped_tab.SelectedCount() == 0 && !collapsed.empty() && collapsed != expanded,
        "collapse command draws only group headers and clears the hidden item selection");
    DispatchMenuCommand(s, app::CmdSelectAll);
    check(grouped_tab.SelectedCount() == 0, "select-all cannot reselect hidden items");
    renderer.motion_enabled_ = true;
    DispatchMenuCommand(s, app::CmdExpandFileGroups);
    const uint64_t reopening = AnimationTimeMs();
    const bool reopening_pending = grouped_tab.file_groups.Tick(reopening + 50, true);
    const auto reopening_pixels = frame(now + 540);
    const bool settled = !grouped_tab.file_groups.Tick(reopening + 250, true);
    check(reopening_pending && settled && !reopening_pixels.empty() && reopening_pixels != collapsed &&
        reopening_pixels != expanded, "expand-all draws an intermediate frame and stops at completion");
    check(HitTestVm(s).pane.EntryCount() == 3 && HitTestVm(s).pane.date_groups == headers &&
        frame(now + 550, false) == expanded, "expand command restores grouped rows and their rendered layout");
    {
        const HighContrastFrameScope contrast(true);
        renderer.motion_enabled_ = true;
        DispatchMenuCommand(s, app::CmdCollapseFileGroups);
        const auto contrast_groups = BuildVm(s, false).pane.file_group_positions;
        check(contrast_groups && !contrast_groups->any_expanded && !contrast_groups->animating,
            "high contrast applies group collapse immediately");
        DispatchMenuCommand(s, app::CmdExpandFileGroups);
    }

    now += 600;
    DispatchMenuCommand(s, app::CmdLayoutTwoVertical);
    auto& single_tab = *s.window_tabs.NewTab(L"C:\\pulse-layout-fixture-single").ActiveFolder();
    single_tab.SetSnapshot(std::make_shared<const std::vector<fs::DirEntry>>());
    single_tab.loading = false;
    BindCurrentLayout(s);
    const auto other_single = frame(now);
    SwitchTab(s, 0);
    const auto destination = BuildVm(s, false);
    check(destination.active_tab == 0 && destination.pane_slots.size() == 2 &&
        destination.splitters.size() == 1, "switching to a split tab updates the layout immediately");
    const auto tab_start = frame(now + 10);
    check(!tab_start.empty() && tab_start == other_single && renderer.pane_layout_surface_.pending,
        "entering a split tab starts from the previously painted single tab");
    const auto tab_middle = frame(now + 90);
    check(!tab_middle.empty() && tab_middle != tab_start && renderer.pane_layout_surface_.pending,
        "entering a split tab produces a distinct intermediate frame");
    SwitchTab(s, 1);
    check(frame(now + 90) == tab_middle && renderer.pane_layout_surface_.pending,
        "switching back to a single tab starts from the current composed frame");
    const auto single_settled = frame(now + 300);
    const bool single_idle = !renderer.SurfaceAnimating() && !renderer.pane_layout_surface_.pending;
    check(!single_settled.empty() && single_settled == frame(now + 301, false) && single_idle,
        "returning to the single tab settles and stops scheduling frames");
    frame(now + 302);

    SwitchTab(s, 0);
    frame(now + 310);
    const auto split_settled = frame(now + 520);
    const bool split_idle = !renderer.SurfaceAnimating();
    check(!split_settled.empty() && split_settled != tab_middle && split_idle &&
        split_settled == frame(now + 530, false), "the split tab settles at its direct drawing");
    frame(now + 540);
    SwitchTab(s, 1);
    check(frame(now + 550) == split_settled && renderer.pane_layout_surface_.pending,
        "leaving a settled split tab starts from its painted layout");
    frame(now + 760);

    auto& another_single_tab = *s.window_tabs.NewTab(L"C:\\pulse-layout-fixture-other").ActiveFolder();
    another_single_tab.SetSnapshot(std::make_shared<const std::vector<fs::DirEntry>>());
    another_single_tab.loading = false;
    BindCurrentLayout(s);
    frame(now + 770);
    check(!renderer.pane_layout_surface_.pending && renderer.pane_title_surfaces_[0].pending,
        "switching between settled single tabs keeps the pane title transition");
    DispatchMenuCommand(s, app::CmdLayoutTwoVertical);
    frame(now + 980);
    const auto other_split = frame(now + 1190);
    SwitchTab(s, 0);
    check(!other_split.empty() && frame(now + 1200) == other_split &&
        renderer.pane_layout_surface_.pending && !renderer.pane_title_surfaces_[0].pending &&
        !renderer.pane_surfaces_[0].pending, "split tabs switch with a single fade across the layout");
    SwitchTab(s, 1);
    check(!frame(now + 1210, false).empty() && !renderer.pane_layout_surface_.HasCurrent(),
        "disabled motion cancels a cross-tab layout transition");
    frame(now + 1220);
    SwitchTab(s, 0);
    check(!frame(now + 1230, true, true).empty() && !renderer.pane_layout_surface_.HasCurrent(),
        "high contrast switches to a split tab directly");

    renderer.SetCompositor(nullptr);
    s.compositor.Shutdown();
    DestroyWindow(s.hwnd);
    s.hwnd = nullptr;
    return failures ? 1 : 0;
}

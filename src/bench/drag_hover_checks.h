// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "../app/app_internal.h"
#include "../app/app_ui_schedule.h"
#include "../app/context_menu.h"
#include <cstdio>
#include <filesystem>

inline int RunDragHoverChecks() {
    using namespace pulse;
    int errors = 0;
    const auto check = [&](bool ok, const char* label) {
        std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", label);
        errors += !ok;
    };
    auto owned = std::make_unique<AppState>();
    auto& s = *owned;
    s.isolatedTest = s.shot.active = true;
    s.appPrefs.persist = s.ctxMenuPrefs.persist = s.places.persist = false;
    s.hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC", L"Drag hover fixture",
        WS_POPUP, -30000, -30000, 1024, 640, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!s.hwnd || !s.compositor.Init(s.hwnd)) {
        check(false, "initialize drag hover fixture");
        if (s.hwnd) DestroyWindow(s.hwnd);
        return 1;
    }
    s.renderer.SetCompositor(&s.compositor);
    s.renderer.SetScale(s.scale);
    s.renderer.SetDetailsPanelVisible(false);
    ShowWindow(s.hwnd, SW_SHOWNOACTIVATE);
    const auto root = std::filesystem::absolute(L"bench_data/drag-hover");
    // Switching tabs requests a fresh listing. A stopped worker reports ERROR_BUSY.
    check(s.worker.Start([](app::WorkResult) {}), "start folder refresh worker");
    for (auto name : {L"source", L"first", L"second"}) {
        std::filesystem::create_directories(root / name);
        auto* tab = s.window_tabs.NewTab((root / name).wstring()).ActiveFolder();
        tab->loading = false;
        auto entries = std::make_shared<std::vector<fs::DirEntry>>(2);
        entries->front().name = L"a.txt";
        entries->back().name = L"b.txt";
        tab->SetSnapshot(entries);
    }
    s.window_tabs.SwitchTab(0);
    BindCurrentLayout(s);
    auto* source = ActiveTab(s);
    source->SelectRange(0, 1);
    auto files = SelectedFullPaths(*source);
    for (auto& file : files) file = ClipboardPath(file);
    const auto tab_point = [&](int index) {
        D2D1_RECT_F rect{};
        const auto vm = BuildVm(s, false);
        check(s.renderer.TabItemRect(vm, static_cast<float>(s.compositor.Width()), index, &rect),
            "target tab is visible");
        return POINT{static_cast<LONG>((rect.left + rect.right) / 2), static_cast<LONG>((rect.top + rect.bottom) / 2)};
    };
    const auto screen = [&](POINT pt) {
        ClientToScreen(s.hwnd, &pt);
        return POINTL{pt.x, pt.y};
    };
    const auto blank = [&] {
        const auto vm = BuildVm(s, false);
        const auto& slot = vm.pane_slots.front();
        const auto rect = s.renderer.PaneListRect(slot.pane, slot.rect);
        return POINT{static_cast<LONG>(rect.left + 50), static_cast<LONG>(rect.bottom - 40)};
    };
    const auto bind = [](app::CommandShortcut shortcut) {
        const app::CommandShortcutOverride overrides[] = {{app::CmdDragHoverTab, shortcut}};
        app::ConfigureCommandShortcuts(overrides);
    };
    constexpr DWORD allowed = DROPEFFECT_COPY | DROPEFFECT_MOVE;
    ui::DropTargetCallbacks callbacks;
    callbacks.drag_over = [&](const auto& paths, POINT pt, DWORD keys, DWORD effects, DWORD preferred) {
        return ResolveDropTarget(s, paths, pt, keys, effects, preferred);
    };
    callbacks.drag_leave = [&] { ClearDropFeedback(s); };
    callbacks.drop = [&](const auto& paths, POINT pt, DWORD keys, DWORD effects, DWORD preferred) {
        return DropExecute(s, paths, pt, keys, effects, preferred);
    };
    s.dropTarget = new ui::WindowDropTarget(s.hwnd, std::move(callbacks));
    auto* data = ui::FileDataObject::Create(files);
    const auto over = [&](POINT pt, DWORD keys = 0) {
        DWORD effect = allowed;
        s.dropTarget->DragOver(MK_LBUTTON | keys, screen(pt), &effect);
        return effect;
    };
    const auto source_point = tab_point(0);
    const auto target_point = tab_point(1);
    DWORD effect = allowed;
    s.dropTarget->DragEnter(data, MK_LBUTTON, screen(source_point), &effect);
    check(!s.dragHoverTab.due, "the active tab never starts a hover");
    bind({});
    auto* first_folder = s.window_tabs.items[1]->ActiveFolder();
    check(over(target_point, MK_CONTROL) == DROPEFFECT_COPY && !s.dragHoverTab.due &&
        s.dropDestDir == first_folder->current_path, "disabled hover still allows direct tab drops");
    first_folder->net_readonly = true;
    check(!over(target_point) && s.dropDestDir.empty(), "read-only tab refuses file drops");
    first_folder->net_readonly = false;
    const auto saved_path = first_folder->current_path;
    first_folder->current_path = app::MakeHomePath();
    check(!over(target_point) && s.dropDestDir.empty(), "virtual tab refuses file drops");
    first_folder->current_path = saved_path;
    bind({app::kDragHover, true});
    over(target_point);
    check(!s.dragHoverTab.due, "a required modifier gates hover");
    over(target_point, MK_CONTROL);
    check(s.dragHoverTab.due && ActiveTab(s) == source, "pressing the modifier arms a delayed switch");
    over(target_point);
    check(!s.dragHoverTab.due, "releasing the required modifier cancels hover");
    app::ConfigureCommandShortcuts({});
    over(target_point);
    s.dropTarget->DragLeave();
    check(!s.dragHoverTab.due && ActiveTab(s) == source, "drag leave cancels the pending tab switch");
    effect = allowed;
    s.dropTarget->DragEnter(data, MK_LBUTTON, screen(target_point), &effect);
    const auto first = s.dragHoverTab;
    check(first.due && s.ui_schedule.deadline && s.ui_schedule.deadline <= first.due &&
        over(target_point, MK_SHIFT) == DROPEFFECT_MOVE && s.dragHoverTab.due == first.due &&
        s.dropDestDir == saved_path, "tab hover offers move without restarting its deadline");
    s.window_tabs.MoveTab(2, 1);
    s.dragHoverTab.due = 1;
    RunUiDeadlines(s, GetTickCount64());
    check(ActiveTab(s) == source && s.dragHoverTab.identity != first.identity && s.dragHoverTab.due > 1,
        "replacing the hovered tab restarts the delay for its new identity");
    s.dragHoverTab.due = 1;
    RunUiDeadlines(s, GetTickCount64());
    check(s.window_tabs.active == 1 && !s.dragHoverTab.due && !s.springEntered &&
        source->SelectedCount() == 2, "stationary OLE drag switches once and retains the source selection");
    const auto destination = ActiveTab(s)->current_path;
    check(over(target_point, MK_CONTROL) == DROPEFFECT_COPY && s.dropDestDir == destination,
        "the tab itself remains a destination after switching");
    check(over(blank(), MK_CONTROL) == DROPEFFECT_COPY && s.dropDestDir == destination &&
        over(blank(), MK_SHIFT) == DROPEFFECT_MOVE && s.dropDestDir == destination,
        "the same drag can choose a copy or move destination inside the newly active tab");
    over(source_point);
    s.dragHoverTab.due = 1;
    effect = allowed;
    s.dropTarget->Drop(data, 0, screen(source_point), &effect);
    check(effect == DROPEFFECT_NONE && s.window_tabs.active == 1 && !s.dragHoverTab.due,
        "releasing on the source folder rejects a redundant transfer without a late switch");
    s.dropTarget->Release();
    s.dropTarget = nullptr;
    data->Release();
    const auto virtual_over = [&](POINT pt) {
        return ResolveVirtualDropTarget(s, pt, MK_LBUTTON, DROPEFFECT_COPY, DROPEFFECT_COPY);
    };
    ActiveTab(s)->net_readonly = true;
    check(virtual_over(source_point) == source->current_path && s.dragHoverTab.due,
        "virtual files can copy directly to a writable tab even from a read-only view");
    ActiveTab(s)->net_readonly = false;
    s.dragHoverTab.due = 1;
    check(virtual_over(source_point) == source->current_path && ActiveTab(s) == source &&
        virtual_over(blank()) == source->current_path, "virtual files can continue to the selected tab's folder");
    ClearDropFeedback(s);
    StopUiScheduling(s);
    s.watches.Stop();
    s.worker.Stop();
    s.renderer.SetCompositor(nullptr);
    s.compositor.Shutdown();
    DestroyWindow(s.hwnd);
    s.hwnd = nullptr;
    return errors ? 1 : 0;
}

// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "../app/context_menu.h"
#include "terminal_menu_cases.h"
#include <commctrl.h>
#include <filesystem>

LRESULT CALLBACK WndProcImpl(HWND, UINT, WPARAM, LPARAM);

inline int RunMouseActionChecks() {
    using namespace pulse;
    using Probe = ops::TerminalMenuTestProbe;
    int failures = 0;
    const auto check = [&](bool passed, const char* label) {
        std::printf("[%s] %s\n", passed ? "PASS" : "FAIL", label);
        failures += !passed;
    };
    auto owned = std::make_unique<AppState>();
    auto& s = *owned;
    s.isolatedTest = true;
    s.appPrefs.persist = s.ctxMenuPrefs.persist = s.places.persist = false;
    s.hwnd = CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"Mouse action fixture",
        WS_POPUP, -30000, -30000, 960, 640, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    // Consume the normal WM_NEW_WINDOW payload without creating a foreground window.
    std::vector<std::wstring> opened;
    const auto receive = [](HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR data) -> LRESULT {
        if (msg != WM_NEW_WINDOW) return DefSubclassProc(hwnd, msg, wp, lp);
        std::unique_ptr<ResolvedOpenTarget> target(reinterpret_cast<ResolvedOpenTarget*>(lp));
        reinterpret_cast<std::vector<std::wstring>*>(data)->push_back(target->folder);
        return 0;
    };
    BYTE original[256]{};
    if (!s.hwnd || !s.compositor.Init(s.hwnd) || !GetKeyboardState(original) ||
        !SetWindowSubclass(s.hwnd, receive, 1, reinterpret_cast<DWORD_PTR>(&opened))) {
        check(false, "initialize isolated mouse action fixture");
        if (s.hwnd) DestroyWindow(s.hwnd);
        return 1;
    }
    SetWindowLongPtrW(s.hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&s));
    s.renderer.SetCompositor(&s.compositor);
    s.renderer.SetScale(s.scale);
    s.renderer.SetDetailsPanelVisible(false);
    s.settings.BindUi(s.appPrefs, s.ctxMenuPrefs, s.index, s.networkIndex, {});
    s.window_tabs.NewTab(app::MakeHomePath()).pinned = true;
    s.window_tabs.NewTab(app::MakeHomePath());
    auto* active = &s.window_tabs.NewTab(app::MakeHomePath());
    BindCurrentLayout(s);
    const auto center = [](D2D1_RECT_F r) {
        return MAKELPARAM(static_cast<int>((r.left + r.right) / 2), static_cast<int>((r.top + r.bottom) / 2));
    };
    const auto tab_point = [&](int index) {
        D2D1_RECT_F r{};
        check(s.renderer.TabItemRect(BuildVm(s, false), static_cast<float>(s.compositor.Width()), index, &r),
            "tab has visible hit-test geometry");
        return center(r);
    };
    const auto middle = [&](LPARAM point, WPARAM keys = 0) {
        WndProcImpl(s.hwnd, WM_MBUTTONDOWN, MK_MBUTTON | keys, point);
        WndProcImpl(s.hwnd, WM_MBUTTONUP, keys, point);
    };
    BYTE keys[256]{};
    check(SetKeyboardState(keys) != FALSE, "isolate mouse modifier state");
    middle(tab_point(0));
    check(s.window_tabs.items.size() == 3 && s.window_tabs.Active() == active,
        "middle click protects pinned tabs without activating them");
    const auto inactive = tab_point(1);
    WndProcImpl(s.hwnd, WM_MBUTTONDOWN, MK_MBUTTON, inactive);
    check(s.middleClick && s.window_tabs.Active() == active && GetCapture() == s.hwnd,
        "middle press arms the pointed background tab without switching");
    s.window_tabs.MoveTab(1, 2);
    WndProcImpl(s.hwnd, WM_MBUTTONUP, 0, inactive);
    check(s.window_tabs.items.size() == 3 && !s.middleClick && !GetCapture(),
        "tab replacement at the same position cancels middle close");
    s.window_tabs.MoveTab(1, 2);
    middle(inactive);
    check(s.window_tabs.items.size() == 2 && s.window_tabs.Active() == active,
        "middle click closes only the pointed background tab");

    auto* tab = ActiveTab(s);
    const auto root = std::filesystem::absolute(L"bench_data/file-selection-ui/mouse-actions");
    tab->current_path = root.wstring();
    tab->loading = false;
    tab->view_mode = ui::ViewMode::LargeIcons;
    auto entries = std::make_shared<std::vector<fs::DirEntry>>(3);
    entries->at(0).name = L"folder";
    entries->at(0).is_dir = true;
    entries->at(1).name = L"file.txt";
    entries->at(2).name = L"folder.lnk";
    entries->at(2).link_target = (root / L"linked").wstring();
    entries->at(2).link_target_is_dir = true;
    for (auto& entry : *entries) entry.full_path = (root / entry.name).wstring();
    tab->SetSnapshot(entries);
    tab->SelectRange(0, 1);
    Probe::Capture(s.ops);
    const auto vm = BuildVm(s, false);
    const auto& slot = vm.pane_slots.front();
    const auto list = s.renderer.PaneListRect(slot.pane, slot.rect);
    ui::ViewLayout layout(slot.pane.view_mode, list, slot.pane.EntryCount(), 0, 0, s.scale);
    const auto double_click = [&](int index, WPARAM modifiers, bool alt = false) {
        const auto point = center(layout.ItemRect(index));
        keys[VK_CONTROL] = (modifiers & MK_CONTROL) ? 0x80 : 0;
        keys[VK_SHIFT] = (modifiers & MK_SHIFT) ? 0x80 : 0;
        keys[VK_MENU] = alt ? 0x80 : 0;
        if (!SetKeyboardState(keys)) check(false, "set double click modifiers");
        WndProcImpl(s.hwnd, WM_LBUTTONDOWN, MK_LBUTTON | modifiers, point);
        WndProcImpl(s.hwnd, WM_LBUTTONUP, modifiers, point);
        WndProcImpl(s.hwnd, WM_LBUTTONDBLCLK, MK_LBUTTON | modifiers, point);
        WndProcImpl(s.hwnd, WM_LBUTTONUP, modifiers, point);
    };
    double_click(0, MK_CONTROL);
    check(opened.size() == 1 && opened.back() == entries->at(0).full_path &&
        tab->current_path == root.wstring() && s.window_tabs.items.size() == 2 && Probe::Empty(s.ops),
        "Ctrl double click sends the pointed folder to a new window and keeps the source location");
    double_click(2, MK_CONTROL);
    check(opened.size() == 2 && opened.back() == entries->at(2).link_target,
        "Ctrl double click resolves a folder shortcut from snapshot metadata");
    double_click(1, MK_CONTROL);
    check(opened.size() == 2 && Probe::TakeVerb(s.ops, entries->at(1).full_path, L"open"),
        "Ctrl double click on a regular file keeps normal open behavior");
    for (int index : {0, 1}) {
        tab->SelectRange(0, 1);
        double_click(index, 0, true);
        check(Probe::TakeVerb(s.ops, entries->at(static_cast<size_t>(index)).full_path, L"properties") &&
            opened.size() == 2 && tab->current_path == root.wstring(),
            "Alt double click requests properties only for the pointed folder or file");
    }
    const app::CommandShortcutOverride custom[] = {
        {app::CmdMiddleCloseTab, {app::kMiddleClick, false, true}},
        {app::CmdDoubleProperties, {app::kDoubleClick, false, true}},
        {app::CmdDoubleOpenWindow, {}},
    };
    app::ConfigureCommandShortcuts(custom);
    double_click(1, MK_SHIFT);
    check(Probe::TakeVerb(s.ops, entries->at(1).full_path, L"properties"),
        "remapped Shift double click uses the pointed file even after range selection");
    double_click(1, 0, true);
    check(Probe::TakeVerb(s.ops, entries->at(1).full_path, L"open"),
        "the old Alt binding falls through to normal open");
    double_click(0, MK_CONTROL);
    check(opened.size() == 2 && tab->current_path == fs::NormalizePath(entries->at(0).full_path),
        "disabled Ctrl double click falls through to same-tab folder navigation");
    Probe::Reset(s.ops);
    keys[VK_CONTROL] = 0;
    check(SetKeyboardState(keys) != FALSE, "clear modifiers before plain middle click");
    const auto current = tab_point(1);
    middle(current);
    check(s.window_tabs.items.size() == 2, "plain middle click no longer closes a remapped tab");
    keys[VK_SHIFT] = 0x80;
    check(SetKeyboardState(keys) != FALSE, "set remapped middle click modifiers");
    middle(current, MK_SHIFT);
    check(s.window_tabs.items.size() == 1 && s.window_tabs.Active()->pinned,
        "remapped Shift middle click closes the active tab");
    keys[VK_SHIFT] = 0;
    check(SetKeyboardState(keys) != FALSE, "release the remapped modifier");
    app::ConfigureCommandShortcuts({});
    s.window_tabs.Active()->pinned = false;
    // Reuse the hidden window and WM_NEW_WINDOW receiver for the keyboard paths.
    const auto keydown = [&](WPARAM key, bool ctrl = false) {
        keys[VK_CONTROL] = ctrl ? 0x80 : 0;
        if (!SetKeyboardState(keys)) check(false, "set navigation shortcut modifiers");
        WndProcImpl(s.hwnd, WM_KEYDOWN, key, 0);
    };
    auto* source = ActiveTab(s);
    source->current_path = root.wstring();
    source->back_stack.push({app::MakeRecentPath()});
    keydown('N', true);
    check(opened.size() == 3 && opened.back() == root.wstring() && ActiveTab(s) == source,
        "Ctrl+N sends the current path to a new window");
    keydown('T', true);
    check(s.window_tabs.items.size() == 2 && ActiveTab(s)->current_path == app::MakeHomePath(),
        "Ctrl+T opens the home page by default");
    keydown('W', true);
    check(s.window_tabs.items.size() == 1 && ActiveTab(s) == source,
        "Ctrl+W closes the active tab");
    const app::CommandShortcutOverride keyboard[] = {
        {app::CmdNewTab, {VK_F8}}, {app::CmdTabClose, {VK_F9}}, {app::CmdBack, {VK_F12}}};
    app::ConfigureCommandShortcuts(keyboard);
    keydown('T', true);
    keydown(VK_BACK);
    check(s.window_tabs.items.size() == 1 && ActiveTab(s)->current_path == root.wstring(),
        "remapped Ctrl+T and Backspace have no hard-coded fallback");
    keydown(VK_F8);
    keydown('W', true);
    check(s.window_tabs.items.size() == 2, "new binding opens a tab and Ctrl+W stays unbound");
    keydown(VK_F9);
    keydown(VK_F12);
    check(s.window_tabs.items.size() == 1 && ActiveTab(s) == source &&
        source->current_path == app::MakeRecentPath(), "custom close and back keys follow tab history");
    app::ConfigureCommandShortcuts({});
    source->back_stack.push({app::MakeStarredPath()});
    keydown(VK_BACK);
    check(source->current_path == app::MakeStarredPath(), "Backspace follows visit history to a non-parent");
    MSG message{};
    keydown('W', true);
    check(PeekMessageW(&message, s.hwnd, WM_CLOSE, WM_CLOSE, PM_REMOVE) != FALSE,
        "Ctrl+W requests window close for the final ordinary tab by default");
    keys[VK_CONTROL] = 0;
    SetKeyboardState(keys);
    middle(tab_point(0));
    check(ActiveTab(s)->current_path == app::MakeHomePath() &&
        PeekMessageW(&message, s.hwnd, WM_CLOSE, WM_CLOSE, PM_REMOVE),
        "middle closing the final tab honors the window close preference");
    SetKeyboardState(original);
    s.watches.Stop();
    s.renderer.SetCompositor(nullptr);
    s.compositor.Shutdown();
    DestroyWindow(s.hwnd);
    s.hwnd = nullptr;
    return failures ? 1 : 0;
}

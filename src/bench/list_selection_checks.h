// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "../app/app_input.h"
#include "../app/app_internal.h"
#include "../app/app_navigation.h"
#include "../app/context_menu.h"
#include "../ui/ui_renderer_internal.h"
#include "terminal_menu_cases.h"
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <psapi.h>

namespace pulse::bench {

inline int RunListSelectionChecks(const std::filesystem::path& root, bool preview_only) {
    int failures = 0;
    const auto check = [&](bool ok, const char* label) {
        std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", label);
        if (!ok) ++failures;
    };
    auto state = std::make_unique<AppState>();
    auto& s = *state;
    s.isolatedTest = s.safeMode = true;
    s.appPrefs.persist = s.places.persist = s.ctxMenuPrefs.persist = false;
    s.hwnd = CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"List fixture", WS_POPUP,
        -30000, -30000, 960, 640, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!s.hwnd || !s.compositor.Init(s.hwnd)) return 2;
    s.renderer.SetCompositor(&s.compositor);
    s.window_tabs.EnsureDefault();
    s.pane = s.window_tabs.Active()->FocusedPane();
    auto& tab = *ActiveTab(s);
    tab.current_path = root.wstring();
    tab.loading = false;
    tab.view_mode = ui::ViewMode::Details;
    if (preview_only) {
        const auto path = root / L"space.txt";
        { std::ofstream file(path); file << "space preview"; }
        auto entries = std::make_shared<std::vector<fs::DirEntry>>(1);
        entries->front().name = path.filename().wstring();
        entries->front().size = std::filesystem::file_size(path);
        tab.SetSnapshot(entries);
        tab.SelectOnly(0);
        constexpr LPARAM repeat = (1LL << 30) | 1;
        HandleKeyDown(&s, s.hwnd, WM_KEYDOWN, VK_SPACE, 1);
        check(s.quickPreview.visible(), "a fresh Space opens preview");
        HandleKeyDown(&s, s.hwnd, WM_KEYDOWN, VK_SPACE, repeat);
        check(s.quickPreview.visible(), "Space repeat reaching the original list does not toggle preview");
        if (const auto preview = s.quickPreview.hwnd()) {
            SendMessageW(preview, WM_KEYDOWN, VK_SPACE, repeat);
            check(s.quickPreview.visible(), "Space repeat after focus changes keeps preview open");
            SendMessageW(preview, WM_KEYUP, VK_SPACE, (1LL << 31) | repeat);
            SendMessageW(preview, WM_KEYDOWN, VK_SPACE, 1);
            check(!s.quickPreview.visible(), "a new press closes preview");
            HandleKeyDown(&s, s.hwnd, WM_KEYDOWN, VK_SPACE, repeat);
            check(!s.quickPreview.visible(), "holding the close key does not reopen preview");
        }
    } else {
        constexpr int count = 200000;
        auto rows = std::make_shared<std::vector<fs::DirEntry>>(count);
        for (auto& row : *rows) row.name = L"row.txt";
        tab.SetSnapshot(rows);
        tab.SelectOnly(5);
        EnsureRowVisible(s, tab, 0);
        PROCESS_MEMORY_COUNTERS before{sizeof(before)}, after{sizeof(after)};
        const auto buckets = tab.selected.bucket_count();
        const auto memory = [](PROCESS_MEMORY_COUNTERS& info) {
            return K32GetProcessMemoryInfo(GetCurrentProcess(), &info, sizeof(info));
        };
        const bool sampled = memory(before);
        const auto begin = std::chrono::steady_clock::now();
        DispatchMenuCommand(s, app::CmdSelectAll);
        const auto time = std::chrono::steady_clock::now() - begin;
        if (sampled && memory(after))
            std::printf("[METRIC] select_all_us=%lld peak_commit_delta=%zu buckets=%zu\n",
                std::chrono::duration_cast<std::chrono::microseconds>(time).count(),
                after.PeakPagefileUsage - before.PeakPagefileUsage, tab.selected.bucket_count());
        check(tab.all_selected && tab.SelectedCount() == count && tab.selected_index == 0 &&
              tab.selection_anchor == 0 && tab.IsSelected(count - 1), "Ctrl+A covers the snapshot and focuses the first row");
        check(tab.selected.empty() && tab.selected.bucket_count() == buckets,
              "selecting all rows does not grow a per-row hash table");
        tab.ClearSelection();
        auto subset = std::make_shared<std::vector<fs::DirEntry>>(4);
        for (auto& row : *subset) row.name = L"one.txt";
        subset->at(0).attrs = FILE_ATTRIBUTE_HIDDEN;
        subset->at(1).ancestor_visibility = FILE_ATTRIBUTE_HIDDEN;
        subset->at(3).name = L"two.log";
        tab.SetSnapshot(subset);
        tab.SelectIndices({0, 1, 2, 3});
        check(!tab.all_selected && tab.SelectedIndices() == std::vector<int>({2, 3}),
              "even an ordered full-size index list cannot bypass visibility");
        tab.SelectIndices({2, 2, 2, 2});
        check(!tab.all_selected && tab.SelectedCount() == 1 && tab.IsSelected(2),
              "duplicate indices cannot turn a subset into select-all");
        DispatchMenuCommand(s, app::CmdSelectAll);
        check(!tab.all_selected && tab.SelectedIndices() == std::vector<int>({2, 3}),
              "hidden items and descendants of hidden folders are excluded");
        tab.filter_text = L"two";
        DispatchMenuCommand(s, app::CmdSelectAll);
        check(tab.SelectedCount() == 1 && tab.IsSelected(3), "filtered select-all stays inside the filter");
        tab.filter_text.clear();
        tab.group_mode = ui::GroupMode::Type;
        ui::PaneViewModel pane;
        app::FillPaneViewModel(pane, *s.pane);
        tab.file_groups.Set(pane.date_groups, -1, true, 1000, false);
        DispatchMenuCommand(s, app::CmdSelectAll);
        check(pane.date_groups && tab.SelectedCount() == 0, "collapsed groups cannot be selected");

        auto links = std::make_shared<std::vector<fs::DirEntry>>(3);
        for (auto& link : *links) { link.name = L"test.lnk"; link.size = 1024; }
        links->at(0).link_target = (root / L"application.exe").wstring();
        links->at(0).link_target_size = 30000000;
        links->at(1).name = L"folder.lnk";
        links->at(1).link_target = (root / L"folder").wstring();
        links->at(1).link_target_is_dir = true;
        ui::PaneViewModel shortcuts;
        shortcuts.snapshot = links;
        for (size_t i = 0; i < links->size(); ++i) {
            const auto& row = ui::MakeVisibleEntry(shortcuts, i);
            check(row.size_value == 1024 && row.size_text == format::ByteSize(1024, true) &&
                  row.is_dir == (i == 1), "shortcut size follows the link itself without changing folder navigation");
        }
        tab.group_mode = ui::GroupMode::None;
        tab.file_groups.Reset();
        tab.SetSnapshot(links);
        using Probe = ops::TerminalMenuTestProbe;
        Probe::Capture(s.ops);
        const auto link_path = (root / links->front().name).wstring();
        tab.SelectOnly(0);
        OpenSelected(s);
        check(tab.SelectedCount() == 1 && Probe::TakeLink(s.ops, link_path) && s.places.FindRecent(link_path),
              "opening and recording a file shortcut preserves the original link");
        tab.SelectIndices({0, 1});
        OpenSelected(s);
        check(tab.SelectedCount() == 2 && Probe::TakeLink(s.ops, link_path),
              "multi-open preserves the program shortcut and skips directory links");
        Probe::Reset(s.ops);
    }
    s.quickPreview.Close();
    s.watches.Stop();
    DestroyWindow(s.hwnd);
    s.hwnd = nullptr;
    return failures ? 1 : 0;
}

} // namespace pulse::bench

// SPDX-License-Identifier: Apache-2.0
#include "../app/app_internal.h"
#include "../app/app_notify_patch.h"
#include "../app/context_menu.h"
#include "../app/directory_projection.h"
#include "../app/folder_sizes_ui.h"
#include "../common/localization.h"
#include "../fs/fs_enum.h"
#include "../ui/ui_renderer_internal.h"
#include "animation_snapshot.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <fstream>
#include <mutex>

int wmain(int argc, wchar_t** argv) {
    using namespace pulse;
    using C = ui::SortColumn;
    using D = ui::SortDirection;
    using F = app::FolderSortMode;
    OleInitialize(nullptr);
    SetEnvironmentVariableW(L"PULSE_TEST_HIDDEN_SHOT", L"1");
    l10n::Initialize(GetModuleHandleW(nullptr), L"en-US");
    int failures = 0;
    const auto check = [&](bool pass, const char* label) {
        std::printf("[%s] %s\n", pass ? "PASS" : "FAIL", label);
        failures += !pass;
    };
    model::SecondarySort secondary;
    secondary.ToggleOrAppend(C::Type, C::Size);
    secondary.ToggleOrAppend(C::Type, C::Size);
    secondary.ToggleOrAppend(C::Type, C::Mtime);
    check(secondary.Priority(C::Type, C::Size) == 2 && secondary.Priority(C::Type, C::Mtime) == 3 &&
        secondary.Levels()[0].direction == D::Desc && !secondary.Append(C::Type, {C::Type, D::Asc}),
        "Shift toggles in place and duplicate columns are rejected");
    const std::wstring path = L"C:\\pulse-multi-sort";
    app::FolderViewPrefs prefs;
    prefs.SetSort(path, C::Type, D::Asc, secondary);
    std::wstring json = L"{\"version\":1";
    prefs.AppendJson(json);
    app::FolderViewPrefs restored;
    restored.ReadJson(json + L"}");
    check(restored.FindSort(path) == app::FolderSortPrefs{C::Type, D::Asc, secondary},
        "per-folder order and directions round trip");
    restored.ReadJson(LR"({"folder_sort_type_asc":["C:\\pulse-multi-sort"],"folder_secondary_sort":[{"path":"C:\\pulse-multi-sort","levels":["folder_sort_size_desc","folder_sort_size_asc"]}]})");
    check(restored.FindSort(path) == app::FolderSortPrefs{C::Type, D::Asc},
        "invalid duplicate levels fall back to the legacy primary sort");

    auto facts = std::make_shared<std::vector<fs::DirEntry>>();
    const auto add = [&](const wchar_t* name, uint64_t size, DWORD time, bool dir = false) {
        auto& entry = facts->emplace_back();
        entry.name = name;
        entry.size = size;
        entry.mtime = {time, 0};
        entry.is_dir = dir;
        entry.attrs = dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
    };
    add(L"a.txt", 1, 2);
    add(L"z.txt", 3, 1);
    add(L"b.txt", 3, 2);
    add(L"y.bin", 2, 3);
    add(L"folder.zip", 0, 4, true);
    const auto sorted = app::ProjectDirectorySnapshot(facts, path, C::Type, D::Asc, F::FoldersFirst, {}, false, secondary);
    check(sorted && sorted->size() == 5 && sorted->at(0).is_dir && sorted->at(1).name == L"y.bin" &&
        sorted->at(2).name == L"z.txt" && sorted->at(3).name == L"b.txt" && sorted->at(4).name == L"a.txt" &&
        facts->front().name == L"a.txt", "ordered ties, independent directions, immutable directory facts");
    model::SecondarySort by_size;
    by_size.ToggleOrAppend(C::Mtime, C::Size);
    check(app::EntryLess(facts->back(), facts->front(), C::Mtime, D::Asc, F::FoldersFirst, path, false, by_size) &&
        !app::EntryLess(facts->back(), facts->front(), C::Mtime, D::Asc, F::FoldersFirst, path) &&
        !app::EntryLess(facts->back(), facts->front(), C::Type, D::Asc, F::Mixed, path, false, secondary) &&
        !app::EntryLess(facts->back(), facts->front(), C::Type, D::Desc, F::FollowDirection, path, false, secondary),
        "multi-sort respects folder placement and retains legacy single-date mixing");
    const model::EntrySortSize known{1, true}, unknown{0, false};
    check(app::EntryLess(facts->front(), facts->at(1), C::Type, D::Asc, F::FoldersFirst, path, false, secondary,
        &known, &unknown), "unknown folder totals sort last at their own priority");
    app::NotifyPatchRequest notification;
    notification.path = path;
    notification.targets = {{nullptr, facts, 0, 0, C::Type, D::Asc, {}},
                            {nullptr, facts, 0, 0, C::Type, D::Asc, secondary}};
    notification.resolved.status = app::NotifyPatch::Applied;
    notification.resolved.events.push_back({FILE_ACTION_REMOVED, L"y.bin", {}});
    notification.resolved.entries.emplace_back();
    app::BuildNotifyProjections(notification);
    check(notification.projections.size() == 2 && notification.projections[0].snapshot &&
        notification.projections[1].snapshot && notification.projections[0].snapshot->at(1).name == L"a.txt" &&
        notification.projections[1].snapshot->at(1).name == L"z.txt",
        "one filesystem change produces separate orders for panes with different tie-breakers");

    auto owned = std::make_unique<AppState>();
    auto& s = *owned;
    s.isolatedTest = true;
    s.appPrefs.persist = s.places.persist = false;
    s.hwnd = CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"Multi-sort", WS_POPUP, -25000, -25000,
                            1280, 640, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!s.hwnd || !s.compositor.Init(s.hwnd)) {
        std::puts("[FAIL] initialize isolated compositor");
        if (s.hwnd) DestroyWindow(s.hwnd);
        owned.reset();
        OleUninitialize();
        return 2;
    }
    s.renderer.SetCompositor(&s.compositor);
    s.renderer.SetDetailsPanelVisible(false);
    s.window_tabs.EnsureDefault();
    s.pane = s.window_tabs.Active()->FocusedPane();
    auto& tab = *ActiveTab(s);
    tab.current_path = path;
    tab.view_mode = ui::ViewMode::Details;
    tab.sort_column = C::Type;
    tab.sort_direction = D::Asc;
    tab.SetSnapshot(facts);
    tab.loading = false;
    tab.SelectOnly(1);
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<app::WorkResult> results;
    check(s.worker.Start([&](app::WorkResult result) {
        std::lock_guard lock(mutex);
        results.push_back(std::move(result));
        changed.notify_all();
    }), "start isolated directory worker");
    const auto settle = [&] {
        const auto generation = tab.pending_generation;
        std::vector<app::WorkResult> ready;
        {
            std::unique_lock lock(mutex);
            changed.wait_for(lock, std::chrono::seconds(5), [&] {
                return std::any_of(results.begin(), results.end(), [&](const auto& result) {
                    return result.generation == generation;
                });
            });
            ready.swap(results);
        }
        for (auto& result : ready) ApplyWorkerResult(s, result);
        return generation && !tab.pending_generation && tab.applied_generation == generation;
    };
    const auto click = [&](C column, bool shift) {
        const auto vm = BuildVm(s, false);
        const auto rect = D2D1::RectF(0, 0, static_cast<float>(s.compositor.Width()), static_cast<float>(s.compositor.Height()));
        const auto pane = vm.pane_slots.empty() ? s.renderer.ContentRect(rect.right, rect.bottom) : vm.pane_slots.front().rect;
        const auto list = s.renderer.PaneListRect(vm.pane, pane);
        const int y = static_cast<int>(list.top - s.renderer.ColumnHeaderHeight() * 0.5f);
        for (int x = static_cast<int>(list.left); x < static_cast<int>(list.right); x += 5) {
            const auto hit = s.renderer.HitTest(vm, rect, static_cast<float>(x), static_cast<float>(y));
            if (hit.region != ui::HitTestResult::ColumnHeader || hit.column != column) continue;
            HandleLButtonDown(&s, s.hwnd, WM_LBUTTONDOWN, MK_LBUTTON | (shift ? MK_SHIFT : 0), MAKELPARAM(x, y));
            return true;
        }
        return false;
    };
    const bool first = click(C::Size, true);
    const auto initial_generation = tab.pending_generation;
    check(first && tab.sort_column == C::Type && tab.secondary_sort.Priority(C::Type, C::Size) == 2,
        "first Shift click in a new tab preserves the primary column");
    const bool next = click(C::Size, true) && click(C::Mtime, true);
    const auto final_generation = tab.pending_generation;
    const bool settled = settle();
    check(first && next && initial_generation && final_generation != initial_generation &&
        tab.secondary_sort == secondary && settled && tab.selected_index == 2 &&
        tab.EntryAt(2).name == L"z.txt" && s.appPrefs.folder_views.FindSort(path) == prefs.FindSort(path),
        "rapid Shift clicks redirect the projection, retain selection and save the entire order");
    app::WorkResult stale;
    stale.path = path;
    stale.generation = tab.applied_generation + 1;
    stale.sort_column = C::Type;
    stale.sort_direction = D::Asc;
    stale.projection_only = true;
    stale.snapshot = facts;
    const auto accepted = tab.snapshot;
    ApplyWorkerResult(s, stale);
    check(accepted != facts && accepted == tab.snapshot, "same primary with stale secondary keys cannot replace the view");
    app::BackgroundViewOptions options;
    options.sort_column = tab.sort_column;
    options.sort_direction = tab.sort_direction;
    options.secondary_sort = tab.secondary_sort;
    const auto menu = app::BuildSortMenu(options);
    check(menu.size() >= 4 && menu[2].radio && menu[2].shortcut == L"1 ↑" &&
        menu[3].shortcut == L"2 ↓" && menu[1].shortcut == L"3 ↑", "menu shows ordered priorities and directions");
    if (argc == 2) {
        const std::filesystem::path output(argv[1]);
        std::filesystem::create_directories(output);
        for (const float scale : {1.5f, 1.0f}) {
            s.scale = scale;
            s.darkMode = scale != 1.0f;
            l10n::SetLanguage(s.darkMode ? L"zh-CN" : L"en-US");
            const auto rect = D2D1::RectF(0, 0, (s.darkMode ? 850 : 1280) * scale, 540 * scale);
            s.compositor.Resize(static_cast<UINT>(rect.right), static_cast<UINT>(rect.bottom));
            s.compositor.RecreateTextFormats(scale);
            s.renderer.SetScale(scale);
            const auto vm = BuildVm(s, false);
            s.compositor.Dc()->BeginDraw();
            s.renderer.Render(vm, rect, ui::MakeTheme(s.darkMode, ui::HexColor(0x0078D4)));
            check(SUCCEEDED(s.compositor.Dc()->EndDraw()) && vm.pane.secondary_sort == secondary &&
                WriteAnimationSnapshot(s.compositor, output / (s.darkMode ? L"dark-150.png" : L"light-100.png")),
                "render numbered headers in the production renderer");
        }
    }
    DispatchMenuCommand(s, app::CmdSortDescending);
    check(tab.sort_direction == D::Desc && tab.secondary_sort == secondary && settle(),
        "menu direction changes only the primary column");
    check(click(C::Type, false) && tab.secondary_sort.Levels().empty() && tab.sort_direction == D::Asc &&
        settle() && s.appPrefs.folder_views.FindSort(path) == app::FolderSortPrefs{C::Type, D::Asc},
        "plain click resets secondary levels in both the listing and folder preference");
    {
        namespace disk = std::filesystem;
        const auto root = disk::current_path() / L"bench_data" /
            (L"sort-size-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
        s.appPrefs.auto_folder_size = false;
        tab.current_path = root.wstring();
        tab.sort_column = C::Name;
        tab.secondary_sort.ToggleOrAppend(C::Name, C::Size);
        auto folders = std::make_shared<std::vector<fs::DirEntry>>(128);
        for (size_t i = 0; i < folders->size(); ++i) {
            auto& entry = (*folders)[i];
            entry.is_dir = true;
            entry.name = std::to_wstring(1000 + i);
        }
        tab.SetSnapshot(folders);
        const auto prepare = [&] {
            auto vm = BuildVm(s, false);
            vm.details = {};
            check(vm.pane_slots.size() == 1 && vm.pane_slots.front().pane.snapshot == tab.snapshot &&
                vm.pane_slots.front().pane.flat_view == tab.FlatView() && !vm.pane_slots.front().pane.loading &&
                vm.pane_slots.front().pane.secondary_sort == tab.secondary_sort,
                "folder size interests use the current ready pane and complete sort order");
            PrepareFolderSizes(s, vm);
            QueueFolderSizeSort(s);
        };
        prepare();
        // Manual calculation only accepts paths included in the current interests.
        size_t requested = 0;
        for (const auto& entry : *folders) {
            const auto child = (root / entry.name).wstring();
            s.folderSizes.Calculate(child);
            if (s.folderSizes.Get(child).state != app::FolderSizeState::Manual) ++requested;
        }
        check(requested == 0 && !s.folder_size_sort_pending,
            "name then size requests zero of 128 ordinary folders and schedules no size sort");
        tab.sort_column = C::Type;
        tab.secondary_sort = {};
        tab.secondary_sort.ToggleOrAppend(C::Type, C::Name);
        tab.secondary_sort.ToggleOrAppend(C::Type, C::Size);
        prepare();
        check(!s.folder_size_sort_pending, "a secondary name also resolves ordinary ties before size");
        tab.secondary_sort = by_size;
        tab.sort_column = C::Mtime;
        prepare();
        check(s.folder_size_sort_pending, "size can still resolve equal modification times");

        const auto nonempty_folder = root / L"a" / L"same", empty_folder = root / L"z" / L"same";
        disk::create_directories(nonempty_folder);
        disk::create_directories(empty_folder);
        const auto fixture = nonempty_folder / L"data.bin";
        std::ofstream(fixture, std::ios::binary).put('x');
        check(disk::is_regular_file(fixture) && disk::file_size(fixture) == 1 && disk::is_empty(empty_folder),
            "flat view fixture contains one byte and an empty sibling");
        auto duplicates = std::make_shared<std::vector<fs::DirEntry>>(2);
        for (auto& entry : *duplicates) {
            entry.is_dir = true;
            entry.name = L"same";
        }
        duplicates->front().full_path = nonempty_folder.wstring();
        duplicates->back().full_path = empty_folder.wstring();
        tab.flat_view_root = tab.current_path;
        tab.sort_column = C::Name;
        tab.secondary_sort = {};
        tab.secondary_sort.ToggleOrAppend(C::Name, C::Size);
        tab.SetSnapshot(duplicates);
        s.folder_size_sort_pending = false;
        prepare();
        for (const auto& entry : *duplicates) s.folderSizes.Calculate(entry.full_path);
        const auto deadline = GetTickCount64() + 5000;
        while ((!s.folderSizes.Get(nonempty_folder.wstring()).has_value || !s.folderSizes.Get(empty_folder.wstring()).has_value) &&
               GetTickCount64() < deadline) Sleep(10);
        const auto larger = s.folderSizes.Get(nonempty_folder.wstring());
        const auto smaller = s.folderSizes.Get(empty_folder.wstring());
        check(larger.has_value && larger.bytes == 1 && smaller.has_value && smaller.bytes == 0,
            "flat view requests and measures both same-named folders");
        if (s.folderSizes.TakeChanged()) QueueFolderSizeSort(s);
        check(s.folder_size_sort_pending, "flat view totals queue a re-sort");
        s.folder_size_sort_due = 0;
        const auto reordered = ApplyFolderSizeSort(s);
        if (!reordered) {
            std::printf("[INFO] folder totals %llu/%llu, states %d/%d, pending %d, gesture %d, keys %d/%d\n",
                larger.bytes, smaller.bytes, static_cast<int>(larger.state), static_cast<int>(smaller.state),
                s.folder_size_sort_pending, s.dragPending || s.scrollbarDragging || s.splitterDragging ||
                s.tabDrag.active || s.paneDragging || s.dropRow >= 0 || !s.dropDestDir.empty() || s.renameIndex >= 0,
                GetKeyState(VK_LBUTTON), GetKeyState(VK_RBUTTON));
        }
        check(reordered && tab.snapshot->front().full_path == empty_folder.wstring() &&
            tab.snapshot->back().full_path == nonempty_folder.wstring(),
            "flat view requests both same-named folders and sorts by their measured sizes before path");
        s.folderSizes.Stop();
        std::ofstream(empty_folder / L"data.bin", std::ios::binary).close();
        auto flat_files = std::make_shared<std::vector<fs::DirEntry>>();
        const bool listed = fs::EnumerateFlatDirectory(root.wstring(), *flat_files, {});
        const auto flat_order = app::ProjectDirectorySnapshot(flat_files, root.wstring(), C::Name,
            D::Asc, F::FoldersFirst, {}, true, tab.secondary_sort);
        check(listed && flat_order && flat_order->size() == 2 && flat_order->front().name == L"data.bin" &&
            flat_order->back().name == L"data.bin" && flat_order->front().size == 0 && flat_order->back().size == 1,
            "real flat listing sorts identical file names by size before the opposite parent path order");
        disk::remove_all(root);
    }
    s.worker.Stop();
    s.renderer.SetCompositor(nullptr);
    s.compositor.Shutdown();
    DestroyWindow(s.hwnd);
    s.hwnd = nullptr;
    owned.reset();
    OleUninitialize();
    return failures != 0;
}

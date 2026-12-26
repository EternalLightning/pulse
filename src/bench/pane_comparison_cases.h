// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "../fs/cloud_state.h"
#include <chrono>

namespace {
int CheckPaneComparison(pulse::AppState& s) {
    using namespace pulse;
    using D = fs::PaneDifference;
    namespace files = std::filesystem;
    int failures = 0;
    const auto check = [&](bool ok, const char* message) {
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << message << std::endl;
        failures += !ok;
    };
    {
        auto x = std::make_shared<std::vector<fs::DirEntry>>(5);
        (*x)[0].name = L"One";
        (*x)[0].mtime.dwLowDateTime = 10;
        (*x)[1].name = L"type";
        (*x)[2].name = L"link";
        (*x)[2].is_reparse = true;
        (*x)[3].name = L"case";
        (*x)[4].name = L"CASE";
        auto y = std::make_shared<std::vector<fs::DirEntry>>(*x);
        y->pop_back();
        (*y)[0].name = L"one";
        (*y)[0].mtime.dwLowDateTime = 20;
        (*y)[1].is_dir = true;
        std::atomic_bool cancelled = false;
        const auto result = fs::ComparePaneSnapshots({x, y}, {}, false, cancelled);
        check(result.differences == 2 && result.unverified == 2 &&
            result.sides[0].rows == std::vector<D>{D::Older, D::Type, D::Unverified, D::Ambiguous, D::Ambiguous} &&
            result.sides[1].rows == std::vector<D>{D::Newer, D::Type, D::Unverified, D::Ambiguous},
            "case-insensitive matching, time direction, type conflicts, links and ambiguous names");
        cancelled = true;
        check(fs::ComparePaneSnapshots({x, y}, {}, true, cancelled).sides[0].rows.empty(),
            "pre-cancelled content comparison returns no partial rows");
    }
    {
        constexpr DWORD attributes[] = {FILE_ATTRIBUTE_OFFLINE, fs::kAttrRecallOnOpen,
            fs::kAttrPinned | fs::kAttrRecallOnDataAccess, 0, fs::kAttrPinned};
        auto x = std::make_shared<std::vector<fs::DirEntry>>(std::size(attributes));
        for (size_t i = 0; i < x->size(); ++i) (*x)[i].name = std::to_wstring(i);
        auto y = std::make_shared<std::vector<fs::DirEntry>>(*x);
        for (size_t i = 0; i < y->size(); ++i) {
            (*y)[i].attrs = attributes[i];
            (*y)[i].size = 1;
        }
        (*x)[3].cloud_recall = true;
        const std::atomic_bool cancelled = false;
        const auto content = fs::ComparePaneSnapshots({x, y}, {}, true, cancelled);
        const auto metadata = fs::ComparePaneSnapshots({x, y}, {}, false, cancelled);
        check(content.unverified == 4 && content.differences == 1 &&
            content.sides[0].rows == std::vector<D>{D::Unverified, D::Unverified, D::Unverified,
                D::Unverified, D::Content} && metadata.differences == 5,
            "content comparison leaves offline, recall and pinned-with-recall files unverified even at unequal sizes");
    }
    const auto output = files::absolute(L"bench_data/pane-comparison");
    const auto root = output / (std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    const auto left = root / L"left";
    const auto right = root / L"right";
    for (const auto& path : {left, right}) {
        files::create_directories(path / L"Folder");
        std::ofstream(path / L"same.txt") << "same";
        std::ofstream(path / L"changed.txt", std::ios::binary)
            << std::string(140000, 'z') << (path == left ? 'x' : 'y');
        std::ofstream(path / L"size.txt") << (path == left ? "x" : "longer");
    }
    std::ofstream(left / L"left.txt") << "a";
    std::ofstream(right / L"right.txt") << "b";
    files::last_write_time(right / L"same.txt", files::last_write_time(left / L"same.txt"));
    files::last_write_time(right / L"changed.txt", files::last_write_time(left / L"changed.txt"));
    auto* layout = s.window_tabs.Active();
    check(!BuildCommandContext(s).can_compare_panes, "single pane does not offer comparison");
    layout->panes.push_back(std::make_unique<app::Pane>());
    layout->layout = app::LayoutPreset::TwoVertical;
    app::RebuildLayoutRoot(*layout);
    BindCurrentLayout(s);
    for (auto& pane : layout->panes) pane->header_animation.opacity = 1.0f;
    auto& a = layout->panes[0]->view;
    auto& b = layout->panes[1]->view;
    for (auto* tab : {&a, &b}) {
        tab->current_path = fs::NormalizePath((tab == &a ? left : right).wstring());
        auto rows = std::make_shared<std::vector<fs::DirEntry>>();
        fs::EnumerateDirectory(tab->current_path, *rows);
        std::sort(rows->begin(), rows->end(), [](const auto& x, const auto& y) { return x.name < y.name; });
        tab->SetSnapshot(rows);
        tab->group_mode = ui::GroupMode::None;
    }
    const auto has = [&](int command) {
        for (const auto& item : app::BuildSplitMenu(1, BuildCommandContext(s))) {
            if (!item.enabled || item.text.empty()) continue;
            for (const auto& child : item.children)
                if (child.enabled && child.command == command && !child.text.empty()) return true;
        }
        return false;
    };
    check(has(app::CmdCompareMetadata) && has(app::CmdCompareContent), "both comparison modes are reachable from Split");
    using Clock = std::chrono::steady_clock;
    const auto elapsed = [](Clock::time_point start) {
        return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    };
    const auto wait = [&](double* apply_ms = nullptr) {
        const auto deadline = GetTickCount64() + 5000;
        while (GetTickCount64() < deadline) {
            MSG message{};
            if (PeekMessageW(&message, s.hwnd, WM_PANE_TOOLS_RESULT, WM_PANE_TOOLS_RESULT, PM_REMOVE)) {
                const auto start = Clock::now();
                ApplyPaneToolsResults(s, message.wParam);
                if (apply_ms) *apply_ms += elapsed(start);
                if (a.comparison && b.comparison) return true;
            } else {
                MsgWaitForMultipleObjectsEx(0, nullptr, 10, QS_POSTMESSAGE, 0);
            }
        }
        return false;
    };
    const auto marked = [](const app::Tab& tab, std::wstring_view name, D status) {
        if (!tab.comparison || tab.comparison->rows.size() != tab.EntryCount()) return false;
        for (size_t i = 0; i < tab.EntryCount(); ++i)
            if ((*tab.snapshot)[i].name == name) return tab.comparison->rows[i] == status;
        return false;
    };
    check(s.worker.Start([&s](app::WorkResult result) {
        std::lock_guard lock(s.resultMutex);
        s.results.push(std::move(result));
    }), "comparison worker starts");
    const auto refresh = [&](app::Tab& tab, RefreshReason reason = RefreshReason::Background) {
        RefreshPath(s, tab.current_path, reason);
        const auto generation = tab.pending_generation;
        const auto deadline = GetTickCount64() + 5000;
        while (tab.pending_generation && GetTickCount64() < deadline) {
            ProcessPendingResults(s);
            ValidatePaneComparison(s);
            if (tab.pending_generation) MsgWaitForMultipleObjectsEx(0, nullptr, 10, QS_POSTMESSAGE, 0);
        }
        return generation && !tab.pending_generation && tab.applied_generation == generation && !tab.listing_failed;
    };
    DispatchMenuCommand(s, app::CmdCompareMetadata);
    check(wait() && marked(a, L"changed.txt", D::Match) && marked(a, L"size.txt", D::Size) &&
        marked(a, L"left.txt", D::LeftOnly) && marked(b, L"right.txt", D::RightOnly) &&
        marked(b, L"Folder", D::BothFolders), "metadata uses source rows and distinguishes unscanned subfolders");
    DispatchMenuCommand(s, app::CmdCompareContent);
    // Leave comparison completion in the mailbox until both live listings have returned.
    check(refresh(a) && refresh(b) && BuildCommandContext(s).comparing_panes,
        "unchanged background listings retain a pending content comparison");
    check(a.SelectedCount() == 0 && b.SelectedCount() == 0,
        "unchanged polls retain empty selections in both panes");
    check(wait() && marked(a, L"changed.txt", D::Content) && marked(b, L"same.txt", D::Equal),
        "content mode detects a difference past the first block despite identical size and mtime");
    check(marked(a, L"size.txt", D::Content) && marked(b, L"size.txt", D::Content),
        "content mode reports different sizes as different content on both sides");
    check(has(app::CmdCompareDifferencesOnly) && has(app::CmdCompareSelect) && has(app::CmdCompareClear),
        "completed comparison exposes filter, selection and stop");
    s.renderer.SetDetailsPanelVisible(false);
    for (int frame = 0; frame < 3; ++frame) {
        const bool dark = frame == 1;
        if (frame == 2) {
            s.appPrefs.vertical_tabs = true;
            for (auto* tab : {&a, &b})
                tab->secondary_sort.ToggleOrAppend(ui::SortColumn::Name, ui::SortColumn::Size);
        }
        l10n::SetLanguage(dark ? L"en-US" : L"zh-CN");
        s.scale = dark ? 1.25f : 1.0f;
        s.darkMode = dark;
        s.renderer.SetScale(s.scale);
        s.compositor.RecreateTextFormats(s.scale);
        s.compositor.Resize(1440, 720);
        auto vm = BuildVm(s, false);
        vm.safe_mode = true;
        check(vm.pane_slots.size() == 2 && vm.pane.comparison == a.comparison && vm.pane.comparison,
            "production view retains comparison marks");
        const auto card = ui::ComparisonCard(vm, s.scale);
        if (vm.pane_slots.size() != 2 || vm.splitters.size() != 1 || card.right <= card.left) {
            check(false, "comparison reserves a central card");
            continue;
        }
        const auto center = (card.left + card.right) * 0.5f;
        const auto rect = D2D1::RectF(0, 0, 1440, 720);
        const auto hit = s.renderer.HitTest(vm, rect, center, (card.top + card.bottom) * 0.5f);
        check(vm.pane_slots[0].rect.right < card.left && vm.pane_slots[1].rect.left > card.right &&
            hit.region == ui::HitTestResult::Splitter && hit.index == 0 &&
            std::abs(FocusedPaneRect(s).right - vm.pane_slots[0].rect.right) < 0.5f,
            "card occupies a distinct gap with a draggable centre and consistent focused pane bounds");
        const auto marks = ui::ComparisonMarks(s.renderer, vm, card, s.scale);
        check(marks.size() == 6 &&
            std::count_if(marks.begin(), marks.end(), [](const auto& mark) { return mark.side == -1; }) == 4 &&
            std::any_of(marks.begin(), marks.end(), [center](const auto& mark) {
                return mark.side == 0 && mark.value == D::LeftOnly && mark.bounds.right < center;
            }) && std::any_of(marks.begin(), marks.end(), [center](const auto& mark) {
                return mark.side == 1 && mark.value == D::RightOnly && mark.bounds.left > center;
            }), "aligned pairs merge once and unrelated single-sided rows remain separate");
        s.compositor.Dc()->BeginDraw();
        s.renderer.Render(vm, D2D1::RectF(0, 0, 1440, 720), ui::MakeTheme(dark, s.accentColor));
        check(SUCCEEDED(s.compositor.Dc()->EndDraw()) && bench::SaveSnapshot(s.compositor,
            output / (frame == 2 ? L"vertical-sort-zh-100.png" : dark ? L"dark-en-125.png" : L"light-zh-100.png")),
            "comparison frame saved");
        if (frame == 2) {
            auto& right_slot = vm.pane_slots[1];
            right_slot.pane.filter_map = std::make_shared<const std::vector<int>>(std::vector<int>{4, 3, 2, 1});
            const auto shifted = ui::ComparisonMarks(s.renderer, vm, card, s.scale);
            check(shifted.size() == 9 && std::none_of(shifted.begin(), shifted.end(),
                [](const auto& mark) { return mark.side < 0; }),
                "filtered reverse order does not pair unrelated rows");
            auto& left_slot = vm.pane_slots[0];
            const auto rows = s.renderer.PaneListRect(left_slot.pane, left_slot.rect);
            const auto row_height = s.renderer.MakePaneLayout(left_slot.pane, left_slot.rect).Metrics().cell_height;
            left_slot.rect.bottom = rows.top + 3 * row_height;
            left_slot.pane.scroll_y = row_height * 0.5f;
            const auto scrolled = ui::ComparisonMarks(s.renderer, vm, card, s.scale);
            check(std::any_of(scrolled.begin(), scrolled.end(), [&](const auto& mark) {
                return mark.side == 0 && mark.source == 1 &&
                    std::abs((mark.bounds.top + mark.bounds.bottom) * 0.5f - rows.top - row_height) < 0.5f;
            }) && std::none_of(scrolled.begin(), scrolled.end(),
                [](const auto& mark) { return mark.side == -1; }),
                "one pane scrolling by a fractional row follows its own visible file positions");
            const auto old_ratio = layout->root->ratio;
            const float moved = center + 80 * s.scale;
            app::ApplySplitRatio(*layout->root, vm.splitters[0].parent_bounds, 8 * s.scale, moved, 0);
            const auto resized = ui::ComparisonCard(BuildVm(s, false), s.scale);
            check(std::abs((resized.left + resized.right) * 0.5f - moved) < 0.5f,
                "splitter drag preserves pointer position while the card is visible");
            layout->root->ratio = old_ratio;
        }
    }
    DispatchMenuCommand(s, app::CmdCompareSelect);
    check(a.SelectedCount() == 3 && b.SelectedCount() == 0, "selection is confined to active pane differences");
    DispatchMenuCommand(s, app::CmdCompareDifferencesOnly);
    ui::PaneViewModel av, bv;
    app::FillPaneViewModel(av, *layout->panes[0], &s.places);
    app::FillPaneViewModel(bv, *layout->panes[1], &s.places);
    check(av.EntryCount() == 3 && bv.EntryCount() == 3 && av.differences_only && bv.differences_only,
        "differences-only projection filters both sides");
    const auto marks_before_poll = a.comparison;
    check(refresh(a) && refresh(a) && refresh(b) && a.comparison == marks_before_poll &&
        a.differences_only && b.differences_only && marked(a, L"changed.txt", D::Content),
        "repeated unchanged polls preserve comparison marks and both filters");
    a.filter_text = L"left";
    DispatchMenuCommand(s, app::CmdCompareSelect);
    check(a.SelectedCount() == 1 && a.selected_index >= 0 && a.EntryAt(a.selected_index).name == L"left.txt",
        "selection intersects existing text filter");
    check(refresh(b, RefreshReason::Explicit), "explicit refresh returns an unchanged live listing");
    const auto restored = BuildVm(s, false);
    check(restored.pane_slots.size() == 2 &&
        std::abs(restored.pane_slots[1].rect.left - restored.pane_slots[0].rect.right - 8 * s.scale) < 0.5f,
        "refresh restores the original divider width");
    check(!a.comparison && !b.comparison && !a.differences_only && !b.differences_only && a.filter_text == L"left",
        "refresh clears both sides without replacing the user's filter");
    DispatchMenuCommand(s, app::CmdCompareMetadata);
    check(wait(), "comparison can restart after explicit refresh");
    DispatchMenuCommand(s, app::CmdCompareDifferencesOnly);
    std::ofstream(right / L"changed.txt", std::ios::binary | std::ios::app) << "more";
    check(refresh(b) && !a.comparison && !b.comparison && !a.differences_only && !b.differences_only,
        "a changed file on an unwatched path invalidates both comparison filters");
    DispatchMenuCommand(s, app::CmdCompareContent);
    std::ofstream(left / L"added.txt") << "new";
    check(refresh(a) && !BuildCommandContext(s).comparing_panes && !a.comparison && !b.comparison,
        "a write before comparison delivery invalidates the pending job");
    DispatchMenuCommand(s, app::CmdCompareContent);
    DispatchMenuCommand(s, app::CmdCompareClear);
    check(!BuildCommandContext(s).comparing_panes, "explicit cancellation clears pending comparison");
    {
        const auto old_a = a.snapshot, old_b = b.snapshot;
        auto x = std::make_shared<std::vector<fs::DirEntry>>(20'000);
        for (size_t i = 0; i < x->size(); ++i) {
            auto& row = (*x)[i];
            row.name = std::to_wstring(i) + (i % 5 == 3 ? L".log" : L".txt");
            if (i % 5 == 1) row.is_reparse = true;
            if (i % 5 == 2) row.attrs = FILE_ATTRIBUTE_HIDDEN;
        }
        auto y = std::make_shared<std::vector<fs::DirEntry>>(*x);
        for (size_t i = 0; i < y->size(); ++i) if (i % 5 != 4) (*y)[i].size = 1;
        a.ClearSelection();
        a.filter_text.clear();
        a.group_mode = ui::GroupMode::Type;
        a.show_hidden_files = false;
        a.SetSnapshot(x);
        b.SetSnapshot(y);
        DispatchMenuCommand(s, app::CmdCompareMetadata);
        check(wait(), "large metadata comparison reaches the live panes");
        DispatchMenuCommand(s, app::CmdCompareDifferencesOnly);
        ui::PaneViewModel grouped;
        app::FillPaneViewModel(grouped, *layout->panes[0], &s.places);
        const auto& groups = grouped.date_groups;
        check(groups && groups->size() == 2 && grouped.EntryCount() == 12'000,
            "unverified rows remain in the filtered view, while hidden and equal rows are absent");
        if (a.comparison && groups && groups->size() == 2) {
            const int log = (*groups)[0].label == L".log" ? 0 : 1;
            a.file_groups.Set(groups, log, true, 1000, false);
            const auto before = Clock::now();
            std::vector<int> matches;
            app::CollectFilterMatches(a, &s.places, matches);
            std::erase_if(matches, [&](int index) { return !fs::IsDifference(a.comparison->rows[index]); });
            a.SelectIndices(matches);
            if (a.selected_index >= 0) EnsureRowVisible(s, a, a.selected_index, true);
            const double baseline_ms = elapsed(before);
            const auto expected = a.SelectedIndices();
            a.ClearSelection();
            const auto start = Clock::now();
            DispatchMenuCommand(s, app::CmdCompareSelect);
            double ui_ms = elapsed(start);
            check(wait(&ui_ms) && a.SelectedCount() == 4000 && a.selected_index == 0 && a.SelectedIndices() == expected &&
                std::all_of(a.selected.begin(), a.selected.end(), [](int index) { return index % 5 == 0; }),
                "background selection skips collapsed, hidden, unverified and equal rows");
            std::cout << "grouped rows=20000 before_ui_ms=" << baseline_ms << " after_ui_ms=" << ui_ms << std::endl;
            a.ClearSelection();
            DispatchMenuCommand(s, app::CmdCompareSelect);
            a.file_groups.Set(groups, log, false, 1001, false);
            check(wait() && !a.SelectedCount(), "group expansion invalidates the queued selection");
            DispatchMenuCommand(s, app::CmdCompareSelect);
            a.filter_text = L"*.log";
            check(wait() && !a.SelectedCount(), "filter changes invalidate the queued selection");
            DispatchMenuCommand(s, app::CmdCompareSelect);
            a.SelectOnly(3);
            check(wait() && a.SelectedCount() == 1 && a.selected_index == 3,
                "a delayed selection cannot replace a newer manual selection");
            a.ClearSelection();
            DispatchMenuCommand(s, app::CmdCompareSelect);
            ++b.navigation_revision;
            ResetInvalidPaneTools(s);
            check(!a.comparison && !b.comparison && !a.SelectedCount(),
                "navigation on the opposite side cancels the outstanding selection");
        }
        DispatchMenuCommand(s, app::CmdCompareClear);
        a.file_groups.Reset();
        a.filter_text.clear();
        a.group_mode = ui::GroupMode::None;
        a.SetSnapshot(old_a);
        b.SetSnapshot(old_b);
    }
    DispatchMenuCommand(s, app::CmdCompareMetadata);
    ++b.navigation_revision;
    ResetInvalidPaneTools(s);
    s.worker.Stop();
    MSG message{};
    while (PeekMessageW(&message, s.hwnd, WM_PANE_TOOLS_RESULT, WM_PANE_TOOLS_RESULT, PM_REMOVE))
        ApplyPaneToolsResults(s, message.wParam);
    check(!a.comparison && !b.comparison && !a.SelectedCount() && !BuildCommandContext(s).comparing_panes,
        "late completion after navigation cannot restore stale marks");
    {
        const auto live = b.snapshot;
        auto cached = std::make_shared<std::vector<fs::DirEntry>>(*live);
        cached->pop_back();
        b.current_path = fs::NormalizePath(L"\\\\fixture.invalid\\share\\right");
        b.SetSnapshot(nullptr);
        b.loading = true;
        app::WorkResult network{};
        network.path = b.current_path;
        network.generation = b.pending_generation = b.applied_generation + 1;
        network.sort_column = b.sort_column;
        network.sort_direction = b.sort_direction;
        network.secondary_sort = b.secondary_sort;
        network.folder_sort = app::FolderSortModeFromInt(s.appPrefs.folder_sort_mode);
        network.snapshot = cached;
        network.final = false;
        ApplyWorkerResult(s, network);
        check(!b.loading && b.EntryCount() + 1 == live->size() && !BuildCommandContext(s).can_compare_panes,
            "an incomplete cached UNC listing is visible but cannot start comparison");
        network.final = true;
        network.snapshot = live;
        ApplyWorkerResult(s, network);
        check(b.snapshot == live && BuildCommandContext(s).can_compare_panes,
            "comparison is enabled after the live UNC listing restores the missing row");
    }
    ClosePaneTools(s);
    files::remove_all(root);
    return failures ? 1 : 0;
}
} // namespace

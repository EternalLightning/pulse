// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "../app/app_internal.h"
#include "../app/image_folder.h"
#include "pcm_fixture.h"
#include <filesystem>
#include <fstream>
#include "../ui/details_column_labels.h"
#include "network_state_cases.h"
#include "drag_hint_application_cases.h"
#include "directory_projection_cases.h"
#include "view_preparation_cases.h"
#include "details_worker_cases.h"
#include "../app/directory_projection.h"
#include "../app/app_column_view.h"
#include "../app/folder_sizes_ui.h"
#include "terminal_menu_cases.h"
#include "../common/localization.h"
#include "../ui/ui_renderer_internal.h"
#include <algorithm>
#include <cstdio>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <string_view>

namespace pulse::fs {
std::wstring NetCacheTestDirectory() { return {}; }
}

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--terminal-only")
        return RunTerminalMenuChecks();
    const bool directory_projection_only = argc == 2 && std::string_view(argv[1]) == "--directory-projection-only";
    const bool view_preparation_only = argc == 2 && std::string_view(argv[1]) == "--view-preparation-only";
    const bool this_pc_sort_only = argc == 2 && std::string_view(argv[1]) == "--this-pc-sort-only";
    const bool folder_size_setting_only = argc == 2 && std::string_view(argv[1]) == "--folder-size-setting-only";
    const bool media_only = argc == 2 && std::string_view(argv[1]) == "--media-columns-only";
    const bool details_worker_only = argc == 2 && std::string_view(argv[1]) == "--details-worker-only";
    const bool drag_hints_only = argc == 2 && std::string_view(argv[1]) == "--drag-hints-only";
    const bool network_state_only = argc == 2 && std::string_view(argv[1]) == "--network-state-only";
    const bool shared_column_only = argc == 2 && std::string_view(argv[1]) == "--shared-column-cancel-only";
    const bool shared_requests_only = argc == 2 && std::string_view(argv[1]) == "--shared-requests-only";
    if (argc != 1 && !shared_column_only && !shared_requests_only && !network_state_only && !directory_projection_only && !drag_hints_only && !view_preparation_only && !details_worker_only &&
        !this_pc_sort_only && !folder_size_setting_only && !media_only) {
        std::fputs("Unknown directory-contract test selector\n", stderr);
        return 2;
    }
    using namespace pulse;
    OleInitialize(nullptr);
    l10n::Initialize(GetModuleHandleW(nullptr), L"en-US");
    int failures = 0;
    const auto check = [&](bool passed, const char* label) {
        std::printf("[%s] %s\n", passed ? "PASS" : "FAIL", label);
        failures += !passed;
    };
    auto owned = std::make_unique<AppState>();
    auto& s = *owned;
    s.isolatedTest = true;
    s.appPrefs.persist = s.places.persist = false;
    s.hwnd = CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"Directory contract fixture",
        WS_OVERLAPPEDWINDOW, -20000, -20000, 1000, 700, nullptr, nullptr,
        GetModuleHandleW(nullptr), nullptr);
    if (!s.hwnd || !s.compositor.Init(s.hwnd)) {
        std::puts("[FAIL] initialize isolated directory-contract compositor");
        if (s.hwnd) DestroyWindow(s.hwnd);
        s.hwnd = nullptr;
        owned.reset(); OleUninitialize();
        return 2;
    }
    s.renderer.SetCompositor(&s.compositor);
    s.window_tabs.EnsureDefault();
    s.pane = s.window_tabs.Active()->FocusedPane();
    if (this_pc_sort_only || folder_size_setting_only || media_only) {
        auto& tab = *ActiveTab(s);
        if (media_only) {
            namespace disk = std::filesystem;
            const auto directory = disk::absolute(disk::path(L"bench_data") /
                (L"audio-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64())));
            const auto path = directory / L"Recording.wav";
            const auto pcm = bench::PcmFixture();
            if (!disk::create_directories(directory)) return 2;
            {
                std::ofstream file(path, std::ios::binary);
                file.write(reinterpret_cast<const char*>(pcm.data()), static_cast<std::streamsize>(pcm.size()));
                check(file.good(), "write an isolated audio sample");
            }
            l10n::SetLanguage(L"zh-CN");
            s.scale = 1.0f;
            s.renderer.SetScale(s.scale);
            s.compositor.RecreateTextFormats(s.scale);
            s.renderer.SetIconNotifyWindow(s.hwnd);
            tab.current_path = directory.wstring();
            tab.view_mode = ui::ViewMode::Details;
            using K = model::DetailsColumnKind;
            tab.details_columns.configured = true;
            tab.details_columns.order = {K::Name, K::Bitrate, K::SampleRate, K::Size};
            auto entries = std::make_shared<std::vector<fs::DirEntry>>(1);
            auto& entry = entries->front();
            entry.name = path.filename().wstring();
            entry.full_path = path.wstring();
            entry.attrs = FILE_ATTRIBUTE_NORMAL;
            entry.size = pcm.size();
            tab.SetSnapshot(entries);
            tab.loading = false;
            const auto rect = D2D1::RectF(0, 0, 1260, 640);
            s.compositor.Resize(1260, 640);
            auto draw = [&] {
                const auto vm = BuildVm(s, false);
                s.compositor.Dc()->BeginDraw();
                s.renderer.Render(vm, rect, ui::MakeTheme(false, ui::HexColor(0x0078D4)));
                return SUCCEEDED(s.compositor.Dc()->EndDraw());
            };
            check(draw(), "render the configured media headers and request visible metadata");
            std::vector<ui::PreviewProperty> values;
            const auto deadline = GetTickCount64() + 10000;
            while (!s.renderer.CachedPreviewProperties(entry.full_path, 0, entry.size, values) &&
                   GetTickCount64() < deadline) {
                MsgWaitForMultipleObjects(0, nullptr, FALSE, 20, QS_ALLINPUT);
                MSG msg{};
                while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
            }
            const auto has = [&](l10n::StringId id, const wchar_t* text) {
                return std::any_of(values.begin(), values.end(), [&](const auto& v) {
                    return v.id == id && v.value == text;
                });
            };
            check(has(l10n::StringId::PreviewPropertyBitrate, L"128 kbps") &&
                  has(l10n::StringId::PreviewPropertySampleRate, L"8000 Hz"),
                  "visible row loads both localized properties from the preview host");
            check(draw() && s.compositor.SaveSnapshot(L"media-columns.png"), "render populated media columns");
            s.renderer.SetIconNotifyWindow(nullptr);
            s.renderer.SharedThumbnailCache()->Reset();
            check(disk::remove(path) && disk::remove(directory), "remove audio sample");
        } else if (this_pc_sort_only) {
            const auto folder = fs::NormalizePath(LR"(C:\pulse-sort-fixture)");
            s.appPrefs.folder_views.SetSort(folder, ui::SortColumn::Mtime, ui::SortDirection::Asc);
            StartLoadingPath(s, tab, L"");
            SetSort(s, ui::SortColumn::Name, ui::SortDirection::Desc);
            StartLoadingPath(s, tab, folder);
            check(tab.sort_column == ui::SortColumn::Mtime && tab.sort_direction == ui::SortDirection::Asc,
                "leaving This PC loads the directory's own sort order");
            check(s.appPrefs.FromJson(s.appPrefs.ToJson()), "reload the saved sort preferences");
            StartLoadingPath(s, tab, L"");
            check(tab.current_path.empty() && tab.sort_column == ui::SortColumn::Name &&
                tab.sort_direction == ui::SortDirection::Desc,
                "returning to This PC restores its separate sort order");
        } else {
            l10n::SetLanguage(L"zh-CN");
            tab.current_path = app::MakeSettingsPath(app::SettingsController::PageName(6));
            s.settings.SelectPage(6);
            app::SettingsEffect effect = app::SettingsEffect::None;
            app::SettingsController::UiCallbacks callbacks;
            callbacks.apply_effects = [&](auto value) { effect = value; };
            s.settings.BindUi(s.appPrefs, s.ctxMenuPrefs, s.index, s.networkIndex, std::move(callbacks));
            s.scale = 1.5f;
            s.renderer.SetScale(s.scale);
            s.compositor.RecreateTextFormats(s.scale);
            const auto rect = D2D1::RectF(0, 0, 1080, 1260);
            s.compositor.Resize(static_cast<UINT>(rect.right), static_cast<UINT>(rect.bottom));
            ui::fluent::Painter painter(&s.compositor);
            painter.SetScale(s.scale);
            auto vm = BuildVm(s, false);
            vm.settings_scroll = s.renderer.SettingsDestinationOffset(vm,
                static_cast<int>(l10n::StringId::AutoFolderSize), rect.right, rect.bottom);
            const auto layout = ui::MakeSettingsLayout(vm, rect, s.scale,
                s.renderer.TitleBarHeight(), 28 * s.scale, &painter);
            const auto& row = layout.auto_folder_size_row;
            const auto hit = s.renderer.HitTest(vm, rect, (row.left + row.right) / 2, (row.top + row.bottom) / 2);
            check(vm.settings_auto_folder_size && row.top >= layout.folder_sort_card.bottom &&
                row.bottom <= layout.density_card.top && row.bottom > row.top &&
                hit.region == ui::HitTestResult::SettingsToggle && hit.index == 35 &&
                !l10n::Get(l10n::StringId::AutoFolderSize).empty(),
                "automatic folder size has a visible, localized toggle and hit target at 150 percent");
            s.settings.ToggleUi(hit.index);
            vm.settings_auto_folder_size = BuildVm(s, false).settings_auto_folder_size;
            check(!vm.settings_auto_folder_size && app::HasEffect(effect, app::SettingsEffect::FolderSizes),
                "the rendered control disables automatic folder size and applies it across windows");
            const auto theme = ui::MakeTheme(false, ui::HexColor(0x0078D4));
            s.compositor.Dc()->BeginDraw();
            s.renderer.Render(vm, rect, theme);
            check(SUCCEEDED(s.compositor.Dc()->EndDraw()), "render the narrow Chinese file-list settings");
            check(s.compositor.SaveSnapshot(L"folder-size-settings-zh-150.png"),
                "save the disabled toggle for visual review");
            const auto& choice = layout.image_view_row[2];
            const auto image_hit = s.renderer.HitTest(vm, rect, (choice.left + choice.right) / 2,
                (choice.top + choice.bottom) / 2);
            check(vm.settings_image_folder_view == 1 && image_hit.region == ui::HitTestResult::SettingsImageFolderView &&
                image_hit.index == 2 && layout.image_view_card.top >= row.bottom &&
                layout.image_view_card.bottom <= layout.density_card.top, "image view choices fit and respond at 150 percent");
            s.settings.ImageFolderView(2);
            app::AppPrefs reloaded;
            check(reloaded.FromJson(s.appPrefs.ToJson()) && reloaded.image_folder_view == 2 &&
                reloaded.FromJson(L"{\"image_folder_view\":9}") && reloaded.image_folder_view == 1,
                "image folder default persists and invalid settings fall back safely");
            l10n::SetLanguage(L"en-US");
            vm = BuildVm(s, false);
            vm.settings_scroll = s.renderer.SettingsDestinationOffset(vm,
                static_cast<int>(l10n::StringId::ImageFolderView), rect.right, rect.bottom);
            s.compositor.Dc()->BeginDraw();
            s.renderer.Render(vm, rect, ui::MakeTheme(true, ui::HexColor(0x0078D4)));
            check(SUCCEEDED(s.compositor.Dc()->EndDraw()) &&
                s.compositor.SaveSnapshot(L"image-folder-en-150.png"), "render English image folder settings");
            s.settings.ResetUi();

            using K = model::DetailsColumnKind;
            auto media = model::DefaultDetailsColumns();
            media.order.insert(media.order.end(), {K::Bitrate, K::SampleRate});
            media.widths[static_cast<size_t>(K::SampleRate)] = 142;
            check(s.appPrefs.folder_views.SetColumnLayout(L"C:\\Audio", media) &&
                reloaded.FromJson(s.appPrefs.ToJson()) &&
                reloaded.folder_views.FindColumnLayout(L"C:\\Audio") == media &&
                ui::DetailsColumnLabel(K::Bitrate) == L"Bit rate" &&
                ui::DetailsColumnLabel(K::SampleRate) == L"Sample rate",
                "both media columns round-trip with widths and localized labels");

            auto photos = std::make_shared<std::vector<fs::DirEntry>>(4);
            (*photos)[0].name = L"a.JPG";
            (*photos)[1].name = L"b.png";
            (*photos)[2].name = L"nested";
            (*photos)[2].is_dir = true;
            (*photos)[3].name = L"desktop.ini";
            (*photos)[3].attrs = FILE_ATTRIBUTE_HIDDEN;
            const auto detect = [&] { return app::IsImageFolder(*photos, [] { return false; }); };
            check(detect() && !app::IsImageFolder({}, [] { return false; }), "image-only folder ignores nested folders and hidden metadata");
            (*photos)[3].attrs = 0;
            check(!detect(), "mixed folder retains details");
            (*photos)[3].attrs = FILE_ATTRIBUTE_HIDDEN;
            const auto folder = fs::NormalizePath(LR"(C:\pulse-image-view-fixture)");
            StartLoadingPath(s, tab, folder);
            app::WorkResult response{};
            response.path = folder;
            response.snapshot = photos;
            response.generation = tab.pending_generation ? tab.pending_generation : 42;
            response.sort_column = tab.sort_column;
            response.sort_direction = tab.sort_direction;
            response.image_folder = detect();
            ApplyWorkerResult(s, response);
            check(tab.view_mode == ui::ViewMode::ExtraLargeIcons && !s.appPrefs.folder_views.Find(folder),
                "opening photos uses default without persisting an automatic choice");
            response.image_folder = false;
            ++response.generation;
            ApplyWorkerResult(s, response);
            check(tab.view_mode == ui::ViewMode::ExtraLargeIcons, "watch updates do not change the current layout");
            s.appPrefs.folder_views.Set(folder, ui::ViewMode::List);
            StartLoadingPath(s, tab, folder);
            check(tab.view_mode == ui::ViewMode::List && !tab.pending_image_view, "saved view wins over image detection");
        }
        s.watches.Stop();
        DestroyWindow(s.hwnd); s.hwnd = nullptr;
        owned.reset(); OleUninitialize();
        return failures ? 1 : 0;
    }
    if (network_state_only || directory_projection_only || drag_hints_only || view_preparation_only || details_worker_only) {
        const int result = details_worker_only ? RunDetailsWorkerCases(s)
            : view_preparation_only ? RunViewPreparationCases(s)
            : drag_hints_only ? RunDragHintApplicationCases(s)
            : network_state_only ? RunNetworkStateCases(s) : RunDirectoryProjectionCases(s);
        DestroyWindow(s.hwnd); s.hwnd = nullptr;
        owned.reset(); OleUninitialize();
        return result;
    }
    auto& name_tab = *ActiveTab(s);
    auto second = std::make_unique<app::Pane>();
    auto& size_tab = second->view;
    s.window_tabs.Active()->panes.push_back(std::move(second));
    app::RebuildLayoutRoot(*s.window_tabs.Active());
    const auto sharing_case = [&](bool reload) {
        wchar_t cwd[MAX_PATH]{};
        GetCurrentDirectoryW(MAX_PATH, cwd);
        const auto fixture = std::wstring(cwd) + L"\\bench_data\\shared-enumeration-" +
            std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
        const auto file_path = fixture + L"\\shared.txt";
        const bool created = CreateDirectoryW(fixture.c_str(), nullptr) != FALSE;
        HANDLE file = created ? CreateFileW(file_path.c_str(), GENERIC_WRITE, 0, nullptr,
            CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr) : INVALID_HANDLE_VALUE;
        if (file == INVALID_HANDLE_VALUE) {
            check(false, "create isolated shared enumeration fixture");
            if (created) RemoveDirectoryW(fixture.c_str());
            return;
        }
        CloseHandle(file);
        std::mutex mutex;
        std::condition_variable changed;
        bool release = false;
        unsigned entered = 0;
        std::vector<app::WorkResult> results;
        s.worker.Start([&](app::WorkResult result) {
            std::lock_guard lock(mutex);
            results.push_back(std::move(result)); changed.notify_all();
        });
        app::WorkerCancellationTestProbe::SetCheckpoint(s.worker, [&] {
            std::unique_lock lock(mutex);
            ++entered; changed.notify_all();
            changed.wait(lock, [&] { return release; });
        });
        bool blocked = false;
        s.shot.active = true;
        name_tab.sort_column = size_tab.sort_column = ui::SortColumn::Name;
        name_tab.sort_direction = size_tab.sort_direction = ui::SortDirection::Asc;
        name_tab.pending_generation = size_tab.pending_generation = 0;
        StartLoadingPath(s, name_tab, fixture);
        {
            std::unique_lock lock(mutex);
            blocked = changed.wait_for(lock, std::chrono::seconds(5), [&] { return entered >= 1; });
        }
        StartLoadingPath(s, size_tab, fixture);
        const auto shared = size_tab.pending_generation;
        const bool shared_before = shared && name_tab.pending_generation == shared;
        StartLoadingPath(s, name_tab, reload ? fixture : L"pulse:fixture-empty");
        {
            std::lock_guard lock(mutex); release = true;
        }
        changed.notify_all();
        {
            std::unique_lock lock(mutex);
            changed.wait_for(lock, std::chrono::seconds(5), [&] {
                return std::any_of(results.begin(), results.end(), [&](const auto& result) {
                    return result.final && result.generation == shared;
                });
            });
        }
        s.worker.Stop();
        for (auto& result : results) ApplyWorkerResult(s, result);
        check(blocked && shared_before && !size_tab.loading && !size_tab.pending_generation &&
              size_tab.EntryCount() == 1 && size_tab.EntryAt(0).name == L"shared.txt" &&
              (!reload || (!name_tab.loading && name_tab.EntryCount() == 1)),
              reload ? "same-path reload preserves a shared pending enumeration" :
                       "one pane navigating away preserves the other pane's pending enumeration");
        s.shot.active = false;
        s.watches.Stop();
        check(DeleteFileW(file_path.c_str()) && RemoveDirectoryW(fixture.c_str()),
              "shared enumeration fixture cleaned");
    };
    const auto column_sharing_case = [&](bool reload) {
        wchar_t cwd[MAX_PATH]{};
        GetCurrentDirectoryW(MAX_PATH, cwd);
        const auto fixture = std::wstring(cwd) + L"\\bench_data\\column-shared-enumeration-" +
            std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
        const auto child = fixture + L"\\child";
        if (!CreateDirectoryW(fixture.c_str(), nullptr) || !CreateDirectoryW(child.c_str(), nullptr)) {
            check(false, "create isolated column shared enumeration fixture");
            RemoveDirectoryW(fixture.c_str());
            return;
        }
        std::mutex mutex;
        std::condition_variable changed;
        bool release = false;
        unsigned entered = 0;
        std::vector<app::WorkResult> results;
        s.worker.Start([&](app::WorkResult result) {
            std::lock_guard lock(mutex);
            results.push_back(std::move(result)); changed.notify_all();
        });
        app::WorkerCancellationTestProbe::SetCheckpoint(s.worker, [&] {
            std::unique_lock lock(mutex);
            ++entered; changed.notify_all();
            changed.wait(lock, [&] { return release; });
        });
        bool blocked = false;
        s.shot.active = true;
        name_tab.column_layout = false;
        name_tab.pending_generation = size_tab.pending_generation = 0;
        size_tab.current_path = fs::NormalizePath(child);
        size_tab.column_layout = true;
        size_tab.column_strip = {};
        size_tab.column_strip.for_path = size_tab.current_path;
        size_tab.SetSnapshot(nullptr);
        app::ColumnStripColumn column;
        column.path = fs::NormalizePath(fixture);
        size_tab.column_strip.ancestors.push_back(std::move(column));
        StartLoadingPath(s, name_tab, fixture);
        {
            std::unique_lock lock(mutex);
            blocked = changed.wait_for(lock, std::chrono::seconds(5), [&] { return entered >= 1; });
        }
        const auto shared = name_tab.pending_generation;
        SyncColumnStrips(s);
        const bool borrowed = shared && size_tab.column_strip.ancestors.front().generation == shared;
        check(blocked && borrowed, "column listing borrows the pane's physically gated pending enumeration");
        StartLoadingPath(s, name_tab, reload ? fixture : L"pulse:fixture-empty");
        const bool reload_shared = !reload || name_tab.pending_generation == shared;
        {
            std::lock_guard lock(mutex); release = true;
        }
        changed.notify_all();
        {
            std::unique_lock lock(mutex);
            changed.wait_for(lock, std::chrono::seconds(5), [&] {
                return std::any_of(results.begin(), results.end(), [&](const auto& result) {
                    return result.final && result.generation == shared;
                });
            });
        }
        s.worker.Stop();
        for (auto& result : results) ApplyWorkerResult(s, result);
        const auto& completed = size_tab.column_strip.ancestors.front();
        check(blocked && borrowed && reload_shared && completed.generation == 0 &&
              completed.snapshot && completed.snapshot->size() == 1 &&
              completed.snapshot->front().name == L"child" &&
              completed.applied_generation == shared,
              reload ? "same-path reload retains an enumeration borrowed by another pane's column" :
                       "pane navigation retains an enumeration borrowed by another pane's column");
        s.shot.active = false;
        size_tab.column_layout = false;
        size_tab.column_strip = {};
        s.watches.Stop();
        check(RemoveDirectoryW(child.c_str()) && RemoveDirectoryW(fixture.c_str()),
              "column shared enumeration fixture cleaned");
    };
    if (shared_column_only || shared_requests_only) {
        if (shared_requests_only) {
            sharing_case(false);
            sharing_case(true);
        }
        column_sharing_case(false);
        column_sharing_case(true);
        s.watches.Stop();
        DestroyWindow(s.hwnd); s.hwnd = nullptr;
        owned.reset(); OleUninitialize();
        return failures ? 1 : 0;
    }
    const std::wstring path = fs::NormalizePath(L"C:\\pulse-directory-contract-memory");
    name_tab.current_path = size_tab.current_path = path;
    size_tab.sort_column = ui::SortColumn::Size;
    auto facts = std::make_shared<std::vector<fs::DirEntry>>(2);
    (*facts)[0].name = L"b.txt"; (*facts)[0].size = 1;
    (*facts)[1].name = L"a.txt"; (*facts)[1].size = 10;
    for (auto& entry : *facts) entry.attrs = FILE_ATTRIBUTE_NORMAL;
    name_tab.pending_generation = 1; size_tab.pending_generation = 2;
    app::WorkResult result{};
    result.path = path; result.generation = 1;
    result.snapshot = app::ProjectDirectorySnapshot(facts, path, name_tab.sort_column,
        name_tab.sort_direction, app::FolderSortMode::FoldersFirst);
    ApplyWorkerResult(s, result);
    name_tab.SelectOnly(1);
    result.generation = 2; result.sort_column = ui::SortColumn::Size; result.snapshot = facts;
    ApplyWorkerResult(s, result);
    check(name_tab.EntryAt(0).name == L"a.txt" && size_tab.EntryAt(0).name == L"b.txt" &&
          name_tab.EntryAt(name_tab.selected_index).name == L"b.txt" && facts->at(0).name == L"b.txt",
          "shared worker completion preserves each pane's order and existing selection");
    std::mutex projection_mutex;
    std::condition_variable projection_ready;
    std::vector<app::WorkResult> projections;
    s.worker.Start([&](app::WorkResult completed) {
        std::lock_guard lock(projection_mutex);
        projections.push_back(std::move(completed)); projection_ready.notify_all();
    });
    SetSort(s, ui::SortColumn::Size, ui::SortDirection::Asc);
    {
        std::unique_lock lock(projection_mutex);
        projection_ready.wait_for(lock, std::chrono::seconds(5), [&] { return !projections.empty(); });
    }
    s.worker.Stop();
    for (auto& projected : projections) ApplyWorkerResult(s, projected);
    check(name_tab.EntryAt(0).name == L"b.txt" &&
          name_tab.EntryAt(name_tab.selected_index).name == L"b.txt" &&
          !name_tab.pending_generation && !name_tab.loading,
          "sort command projects current facts without enumeration or selection loss");
    name_tab.sort_column = ui::SortColumn::Name;
    for (auto* tab : {&name_tab, &size_tab}) {
        tab->column_layout = true;
        tab->column_strip.for_path = path;
        app::ColumnStripColumn column;
        column.path = path; column.snapshot = facts; column.requested = true;
        tab->column_strip.ancestors.push_back(std::move(column));
    }
    SyncColumnStrips(s);
    auto& name_column = name_tab.column_strip.ancestors.front();
    auto& size_column = size_tab.column_strip.ancestors.front();
    check(name_column.snapshot->at(static_cast<size_t>(name_column.rows->at(0))).name == L"a.txt" &&
          size_column.snapshot->at(static_cast<size_t>(size_column.rows->at(0))).name == L"b.txt",
          "column source indices use the owning pane's sort projection");
    result.generation = 10;
    NoteColumnStripResult(s, result);
    const auto accepted = name_column.snapshot;
    result.generation = 9;
    result.snapshot = std::make_shared<std::vector<fs::DirEntry>>();
    NoteColumnStripResult(s, result);
    check(name_column.applied_generation == 10 && name_column.generation == 0 &&
          name_column.snapshot == accepted && size_column.snapshot == accepted,
          "older column completion cannot overwrite a newer applied generation");
    result.generation = 11; result.error = true;
    name_column.generation = size_column.generation = 11;
    NoteColumnStripResult(s, result);
    result.generation = 10; result.error = false; result.snapshot = facts;
    NoteColumnStripResult(s, result);
    check(name_column.error && name_column.applied_generation == 11,
          "newer column error also rejects stale successful completion");
    sharing_case(false);
    sharing_case(true);
    column_sharing_case(false);
    column_sharing_case(true);
    name_tab.current_path = L"pulse:search:fixture";
    name_tab.pending_generation = 900;
    index::SearchResult partial;
    partial.incomplete = true; partial.error = ERROR_BAD_NETPATH; partial.total = 1;
    index::Hit hit;
    hit.name = L"local.txt"; hit.path = L"C:\\fixture\\local.txt";
    partial.hits.push_back(std::move(hit));
    DeliverIndexSearchResult(s, 900, std::move(partial));
    check(name_tab.EntryCount() == 1 && name_tab.banner_type == app::BannerType::SearchIncomplete &&
          !name_tab.banner_message.empty() && !name_tab.loading,
          "incomplete filename search displays local rows and an error banner without remaining pending");
    name_tab.filename_live_generation = 900;
    index::SearchResult complete;
    DeliverIndexSearchResult(s, 900, std::move(complete));
    check(name_tab.EntryCount() == 0 && name_tab.banner_type != app::BannerType::SearchIncomplete,
          "complete filename refresh clears the earlier failure banner");
    s.detailsSelPath = L"C:\\fixture\\same.txt";
    s.detailsProbeGeneration = name_tab.applied_generation;
    s.detailsProbeViewGeneration = name_tab.view_generation;
    s.detailsProbeSnapshot = name_tab.snapshot;
    s.detailsProbeTick = GetTickCount64();
    check(!ShouldRequestDetailsMeta(s, name_tab, s.detailsSelPath),
          "an unchanged current details version reuses its metadata");
    name_tab.SetSnapshot(std::make_shared<std::vector<fs::DirEntry>>());
    check(ShouldRequestDetailsMeta(s, name_tab, s.detailsSelPath),
          "same-path snapshot replacement requests fresh details metadata");
    s.detailsRequestId = 50;
    DetailsMetaResult stale;
    stale.path = s.detailsSelPath; stale.window_epoch = s.detailsWindowEpoch; stale.request_id = 49;
    stale.meta.owner = L"stale";
    s.detailsOwner = L"current";
    check(!ApplyDetailsMetaResult(s, stale) && s.detailsOwner == L"current",
          "same-path old metadata request cannot overwrite current facts");
    stale.request_id = 50; stale.window_epoch = app::NextDetailsWindowEpoch();
    check(!ApplyDetailsMetaResult(s, stale) && s.detailsOwner == L"current",
          "a reused window handle cannot accept metadata from an old window epoch");
    stale.window_epoch = s.detailsWindowEpoch; stale.attrs_valid = true;
    check(ApplyDetailsMetaResult(s, stale) && s.detailsOwner == L"stale" && s.detailsSelValid,
          "matching window and request epochs apply details metadata normally");
    failures += RunDetailsWorkerCases(s);
    s.watches.Stop();
    DestroyWindow(s.hwnd); s.hwnd = nullptr;
    owned.reset(); OleUninitialize();
    return failures ? 1 : 0;
}

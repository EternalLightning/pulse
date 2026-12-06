// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "app_ui_schedule.h"
#include "archive_navigation.h"
#include "shell_selection.h"
#include "../ops/archive.h"
// app_runtime.cpp — extracted from app_main.cpp.
#include "app_internal.h"
#include "../common/frame_profile.h"
#include "cloud_roots.h"
#include "../fs/cloud_sync_probe.h"
#include "../ui/cloud_status.h"
#include "app_terminal.h"
#include "app_column_view.h"
#include "app_pane_tools.h"
#include "app_surface_scroll.h"
#include "pane_animations.h"
#include "folder_sizes_ui.h"
#include "index_volume_badge.h"
#include "about_info.h"
#include "shortcut_settings_ui.h"
#include "home_quick_access_ui.h"
#include "settings_transfer_ui.h"
#include "../ui/lumatext_renderer.h"
#include "../ui/fluent_menu.h"
#include "../ui/drag_drop.h"
#include "../ui/file_operation_dialog.h"
#include "../ui/batch_rename_dialog.h"
#include "../ui/quick_preview_window.h"
#include "../ui/typography.h"
#include "../ui/color_picker.h"
#include "../common/localization.h"
#include "../common/text_format.h"
#include "../model/drive_labels.h"
#include "../common/known_folder_labels.h"
#include "../common/path_utils.h"
#include "../common/file_identity.h"
#include "../common/display_path.h"
#include "../common/diagnostics_exporter.h"
#include "snapshot_patch.h"
#include "session.h"
#include "context_menu.h"
#include "system_ctx_model.h"
#include "batch_rename.h"
#include "link_resolve.h"
#include "duplicate_scan.h"
#include "resource.h"
#include "pulse_version.h"
#include "../ops/clipboard.h"
#include "../ipc/ctx_menu_util.h"
#include "../ipc/shell_query_client.h"
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <uxtheme.h>
#include <psapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <algorithm>
#include <cmath>
#include <cwctype>
#include <thread>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <unordered_set>

using namespace pulse;

namespace {

struct DetailsMetaRequest {
    HWND hwnd = nullptr;
    std::wstring path;
    uint64_t window_epoch = 0, request_id = 0;
};

class DetailsMetaWorker {
public:
    void Submit(HWND hwnd, std::wstring path, uint64_t window_epoch, uint64_t request_id) {
        if (!hwnd || path.empty()) return;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            pending_ = DetailsMetaRequest{hwnd, std::move(path), window_epoch, request_id};
            if (!thread_.joinable()) thread_ = std::thread([this] { Run(); });
        }
        cv_.notify_one();
    }

private:
    void Run() {
        for (;;) {
            DetailsMetaRequest request;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                cv_.wait(lock, [this] { return pending_.has_value(); });
                request = std::move(*pending_);
                pending_.reset();
            }
            auto result = std::make_unique<DetailsMetaResult>();
            result->path = request.path;
            result->window_epoch = request.window_epoch;
            result->request_id = request.request_id;
            struct File {
                HANDLE value;
                ~File() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
            } file{app::OpenDetailsMetadataFile(request.path)};
            BY_HANDLE_FILE_INFORMATION fad{};
            FileIdentity original;
            if (file.value != INVALID_HANDLE_VALUE && ReadFileIdentity(file.value, original) &&
                GetFileInformationByHandle(file.value, &fad)) {
                result->attrs_valid = true;
                result->created = fad.ftCreationTime;
                result->modified = fad.ftLastWriteTime;
                result->accessed = fad.ftLastAccessTime;
            }
            ipc::ShellQueryRequest shell_request;
            shell_request.kind = ipc::ShellQueryKind::TypeName;
            shell_request.path = path::StripExtendedPathPrefix(request.path);
            if (result->attrs_valid) shell_request.attributes = fad.dwFileAttributes;
            ipc::ShellQueryResult shell_result;
            const auto cancelled = [this, &request] {
                std::lock_guard<std::mutex> lock(mutex_);
                return pending_.has_value() &&
                    (pending_->window_epoch != request.window_epoch || pending_->request_id != request.request_id);
            };
            if (ipc::QueryShell(shell_request, shell_result, cancelled) &&
                SUCCEEDED(shell_result.error) && !shell_result.text.empty())
                result->type_name = std::move(shell_result.text);
            if (result->attrs_valid) {
                result->meta = app::FetchDetailsMeta(file.value, request.path,
                    (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0);
                FileIdentity current;
                BY_HANDLE_FILE_INFORMATION after{};
                if (!ReadPathFileIdentity(request.path, current) || !(current == original) ||
                    !GetFileInformationByHandle(file.value, &after) ||
                    CompareFileTime(&fad.ftLastWriteTime, &after.ftLastWriteTime) != 0 ||
                    fad.nFileSizeHigh != after.nFileSizeHigh || fad.nFileSizeLow != after.nFileSizeLow) {
                    result->attrs_valid = false;
                    result->type_name.clear();
                    result->meta = {};
                }
            }
            if (PostMessageW(request.hwnd, WM_DETAILS_META, 0, reinterpret_cast<LPARAM>(result.get())))
                result.release();
        }
    }

    std::mutex mutex_;
    std::condition_variable cv_;
    std::optional<DetailsMetaRequest> pending_;
    std::thread thread_;
};

DetailsMetaWorker& GetDetailsMetaWorker() {
    // Native security/volume probes can still wait on an offline provider.
    static auto* worker = new DetailsMetaWorker();
    return *worker;
}

void RefreshDuplicateGroupViews(AppState& s) {
    constexpr size_t kMaxGroups = 80;
    constexpr size_t kMaxFiles = 40;
    s.dup_view_cache.clear();
    const size_t group_n = (std::min)(s.duplicateScan.groups.size(), kMaxGroups);
    s.dup_view_cache.reserve(group_n);
    for (size_t g = 0; g < group_n; ++g) {
        const auto& group = s.duplicateScan.groups[g];
        ui::DuplicateGroupView view;
        wchar_t title[128]{};
        swprintf_s(title, l10n::Get(l10n::StringId::DupGroupFormat).c_str(),
                   format::ByteSize(group.size).c_str(),
                   static_cast<int>(group.files.size()));
        view.title = title;
        const size_t file_n = (std::min)(group.files.size(), kMaxFiles);
        view.files.reserve(file_n);
        for (size_t f = 0; f < file_n; ++f) {
            ui::DuplicateFileView file;
            file.name = group.files[f].name;
            file.path = group.files[f].path;
            FILETIME time{};
            time.dwLowDateTime = static_cast<DWORD>(group.files[f].modified);
            time.dwHighDateTime = static_cast<DWORD>(group.files[f].modified >> 32);
            file.detail = group.files[f].path + L"  " + format::LocalFileTime(time);
            file.keep = f == group.keep_index;
            view.files.push_back(std::move(file));
        }
        s.dup_view_cache.push_back(std::move(view));
    }
    s.dup_view_epoch = s.duplicateScan.result_epoch;
    s.dup_view_language = s.appPrefs.language;
}

} // namespace

namespace pulse {

bool ShouldRequestDetailsMeta(const AppState& s, const app::Tab& tab, const std::wstring& path) {
    return s.detailsSelPath != path || s.detailsProbeGeneration != tab.applied_generation ||
        s.detailsProbeViewGeneration != tab.view_generation || s.detailsProbeSnapshot.lock() != tab.snapshot ||
        GetTickCount64() - s.detailsProbeTick >= 30000;
}

bool ApplyDetailsMetaResult(AppState& s, DetailsMetaResult& result) {
    if (result.path != s.detailsSelPath || result.window_epoch != s.detailsWindowEpoch ||
        result.request_id != s.detailsRequestId) return false;
    s.detailsSelValid = result.attrs_valid;
    if (result.attrs_valid) {
        s.detailsCreated = result.created;
        s.detailsModified = result.modified;
        s.detailsAccessed = result.accessed;
    }
    s.detailsTypeName = std::move(result.type_name);
    s.detailsMetaPath = result.path;
    s.detailsOwner = std::move(result.meta.owner);
    s.detailsPermissions = std::move(result.meta.permissions);
    s.detailsDrive = std::move(result.meta.drive);
    s.detailsFileSystem = std::move(result.meta.file_system);
    s.detailsFreeSpace = std::move(result.meta.free_space);
    return true;
}
void RememberLayoutFocus(AppState& s) {
    for (auto& owned : s.window_tabs.items) {
        if (!owned) continue;
        int focused = owned->focused_index;
        bool saw_focus = false;
        int target_here = -1;
        for (size_t i = 0; i < owned->panes.size(); ++i) {
            if (owned->panes[i].get() == s.pane) {
                focused = static_cast<int>(i);
                saw_focus = true;
            }
            if (owned->panes[i].get() == s.targetPane)
                target_here = static_cast<int>(i);
        }
        if (saw_focus) owned->focused_index = focused;
        if (s.targetPane) {
            if (target_here >= 0) owned->target_index = target_here;
        } else if (saw_focus) {
            owned->target_index = -1;
        }
    }
}

std::vector<std::wstring> VisibleFolderPaths(const AppState& s) {
    std::vector<std::wstring> paths;
    const app::LayoutTab* tab = s.window_tabs.Active();
    if (!tab) return paths;
    std::vector<app::Pane*> vis;
    if (tab->root) tab->root->CollectPanes(vis);
    else {
        vis.reserve(tab->panes.size());
        for (const auto& pane : tab->panes) {
            if (pane) vis.push_back(pane.get());
        }
    }
    for (app::Pane* pane : vis) {
        const app::Tab* view = pane ? pane->ActiveTab() : nullptr;
        if (!view || view->current_path.empty() || fs::IsVirtualPath(view->current_path))
            continue;
        paths.push_back(fs::NormalizePath(view->current_path));
    }
    return paths;
}

void SyncVisibleWatches(AppState& s) {
    s.systemIntegration.Publish(s);
    const HWND hwnd = s.hwnd;
    PostMessageW(hwnd, WM_GIT_STATUS_CHANGED, 0, 0);
    const auto notify = [&s, hwnd](const std::wstring& path, bool overflow,
                                  std::vector<fs::DirNotifyEvent> events, bool flat) {
        std::lock_guard<std::mutex> lock(s.notify_mu);
        const bool first = s.notify_queue.empty();
        s.notify_queue.push_back({path, overflow, std::move(events), flat});
        if (first) PostMessageW(hwnd, WM_UI_KICK, 0, 0);
    };
    std::vector<std::wstring> normal_paths, flat_paths;
    if (const auto* layout = LiveLayout(static_cast<const AppState&>(s))) {
        std::vector<app::Pane*> visible;
        if (layout->root) layout->root->CollectPanes(visible);
        else for (const auto& pane : layout->panes) visible.push_back(pane.get());
        for (const auto* pane : visible) {
            const auto* tab = pane ? pane->ActiveTab() : nullptr;
            if (!tab || tab->current_path.empty() || fs::IsVirtualPath(tab->current_path)) continue;
            auto& paths = tab->FlatView() ? flat_paths : normal_paths;
            paths.push_back(tab->current_path);
        }
    }
    s.watches.Sync(normal_paths, [notify](const auto& path, bool overflow, auto events) {
        notify(path, overflow, std::move(events), false);
    });
    s.flat_watches.Sync(flat_paths, [notify](const auto& path, bool overflow, auto events) {
        notify(path, overflow, std::move(events), true);
    }, true);
}

void BindCurrentLayout(AppState& s) {
    SyncEmbeddedTerminal(s, true);
    CancelPendingListRowClick(s);
    CancelAppSurfaceScroll(s);
    app::LayoutTab* tab = s.window_tabs.Active();
    if (!tab || tab->panes.empty()) {
        s.pane = nullptr;
        s.targetPane = nullptr;
        ResetInvalidPaneTools(s);
        SyncVisibleWatches(s);
        return;
    }
    tab->focused_index = std::clamp(tab->focused_index, 0,
                                    static_cast<int>(tab->panes.size()) - 1);
    s.pane = tab->panes[static_cast<size_t>(tab->focused_index)].get();
    if (tab->target_index >= 0 &&
        tab->target_index < static_cast<int>(tab->panes.size())) {
        s.targetPane = tab->panes[static_cast<size_t>(tab->target_index)].get();
    } else {
        s.targetPane = nullptr;
    }
    if (!tab->root) app::RebuildLayoutRoot(*tab);
    ResetInvalidPaneTools(s);
    for (size_t i = 0; i < tab->panes.size(); ++i) {
        tab->panes[i]->focused = (static_cast<int>(i) == tab->focused_index);
        tab->panes[i]->target = (tab->panes[i].get() == s.targetPane);
    }
    if (app::Tab* view = s.pane->ActiveTab()) {
        s.scrollTargetY = view->scroll_y;
        s.scrollAnimating = false;
    }
    SyncVisibleWatches(s);
}

void SelectLaunchedFile(AppState& s, const ResolvedOpenTarget& target, app::Tab* tab) {
    if (!tab) tab = ActiveTab(s);
    if (!tab || target.file_leaf.empty() || target.file_path.empty() ||
        !app::SameShellPath(tab->current_path, target.folder)) return;
    // Resolve through the same visible snapshot/filter checks as Shell delivery.
    // Loading or stale snapshots retain only the deferred selection intent.
    std::vector<int> rows;
    const bool delivered = app::ApplyShellSelection(*tab, s.places, {target.file_path},
        SVSI_SELECT | SVSI_DESELECTOTHERS | SVSI_ENSUREVISIBLE, rows);
    if (delivered && !rows.empty() && tab == ActiveTab(s)) EnsureRowVisible(s, *tab, rows.back());
    // A filter that currently excludes (or cannot resolve) the requested row
    // must not gain an invisible selection through later listing restoration.
    if (!delivered && !tab->filter_text.empty()) return;
    tab->pending_selected_name = tab->FlatView() ? fs::NormalizePath(target.file_path) : target.file_leaf;
    tab->pending_selected_names = {tab->pending_selected_name};
    tab->pending_ensure_selection_visible = true;
}

void RestoreAppWindow(AppState& s) {
    if (s.core.global_ui_owner == s.hwnd) {
        s.tray_controller.RestoreWindow();
    } else if (s.hwnd) {
        const bool was_hidden = !IsWindowVisible(s.hwnd);
        if (was_hidden) s.compositor.QueueShowTransition();
        ShowWindow(s.hwnd, IsIconic(s.hwnd) ? SW_RESTORE : SW_SHOW);
        if (was_hidden) InvalidateRect(s.hwnd, nullptr, FALSE);
        SetForegroundWindow(s.hwnd);
    }
}

void OpenFolderInNewTab(AppState& s, const std::wstring& raw) {
    OpenFolderInNewTab(s, ResolveOpenTarget(raw));
}

void OpenFolderInNewTab(AppState& s, const ResolvedOpenTarget& target) {
    RestoreAppWindow(s);
    if (target.this_pc) {
        for (size_t i = 0; i < s.window_tabs.items.size(); ++i) {
            if (!s.window_tabs.items[i]) continue;
            for (auto& pane : s.window_tabs.items[i]->panes) {
                if (!pane || !pane->ActiveTab() || !pane->ActiveTab()->current_path.empty()) continue;
                SwitchTab(s, i); FocusPane(s, pane.get()); return;
            }
        }
        OpenTabAt(s, L""); return;
    }
    if (!target.folder.empty() && !ActivateExistingFolderTab(s, target.folder)) NewTab(s, target.folder);
    else InvalidateRect(s.hwnd, nullptr, FALSE);
    if (!target.folder.empty()) SelectLaunchedFile(s, target);
}

void PostWorkerResult(AppState& s, app::WorkResult res) {
    {
        std::lock_guard<std::mutex> lock(s.resultMutex);
        s.results.push(std::move(res));
    }
    PostMessageW(s.hwnd, WM_WORKER_RESULT, 0, 0);
}

bool QueueViewProjection(AppState& s, std::function<bool()> work) {
    if (!s.hwnd) return false;
    const auto changed = std::make_shared<bool>(false);
    return s.worker.EnqueueIo([changed, work = std::move(work)] { *changed = work(); },
        [changed, hwnd = s.hwnd] {
            if (*changed) PostMessageW(hwnd, WM_WORKER_RESULT, 0, 0);
        }, app::WorkerPool::IoLane::Local);
}

static app::SubmitViewProjection ProjectionSubmitter(AppState& s) {
    return [&s](std::function<bool()> work) { return QueueViewProjection(s, std::move(work)); };
}

void FillAppPaneViewModel(AppState& s, ui::PaneViewModel& out, const app::Pane& pane) {
    app::FillPaneViewModel(out, pane, &s.places, ProjectionSubmitter(s));
}

D2D1_RECT_F FocusedPaneRect(const AppState& s) {
    D2D1_RECT_F content = s.renderer.ContentRect(
        static_cast<float>(s.compositor.Width()), static_cast<float>(s.compositor.Height()));
    if (!Root(s) || !s.pane) return content;
    std::vector<std::pair<app::Pane*, D2D1_RECT_F>> laid;
    app::LayoutSplitTree(*Root(s), content, 8.0f * s.scale, laid);
    for (const auto& item : laid) {
        if (item.first == s.pane) return item.second;
    }
    return laid.empty() ? content : laid.front().second;
}

app::Pane* PaneAtSlot(AppState& s, int index) {
    if (!Root(s)) return s.pane;
    std::vector<app::Pane*> visible;
    Root(s)->CollectPanes(visible);
    if (index >= 0 && index < static_cast<int>(visible.size())) return visible[static_cast<size_t>(index)];
    return s.pane;
}

// Defined further below; the details-panel fill in BuildVm needs it.
std::wstring EntryFullPath(const app::Tab& tab, int index);

D2D1_RECT_F ListRect(const AppState& s) {
    ui::PaneViewModel layout;
    const app::Tab* tab = s.pane ? s.pane->ActiveTab() : nullptr;
    if (tab) {
        // Only project geometry inputs; building the full VM here can recurse
        // through details-panel layout and materialize snapshot-derived data.
        layout.view_mode = tab->EffectiveViewMode();
        layout.banner_message = tab->banner_message;
        if (const auto& banner = tab->banner_animation; banner.MatchesPath(tab->current_path)) {
            layout.banner_message = banner.message;
            layout.banner_expansion = banner.expansion.value;
        }
        std::wstring virtual_kind;
        app::ParsePulsePath(tab->current_path, &virtual_kind, nullptr);
        layout.is_recent = virtual_kind == L"recent";
        layout.is_query_search = virtual_kind == L"search";
        layout.is_changes = virtual_kind == L"changes";
        if (layout.is_changes) {
            layout.banner_message = l10n::Get(l10n::StringId::ChangeScope);
            layout.change_status_text = tab->change_status_text;
        }
        if (tab->column_layout) app::FillColumnStripView(layout.column_strip, *tab);
    }
    return s.renderer.PaneListRect(layout, FocusedPaneRect(s));
}
bool ScrollbarGeometry(const AppState& s, const ui::PaneViewModel& pane,
                              D2D1_RECT_F& track, D2D1_RECT_F& thumb, float& maxScroll) {
    return s.renderer.PaneScrollbarGeometry(pane, FocusedPaneRect(s), track, thumb, maxScroll);
}

bool HorizontalScrollbarGeometry(const AppState& s, const ui::PaneViewModel& pane,
                                         D2D1_RECT_F& track, D2D1_RECT_F& thumb,
                                         float& maxScroll) {
    track = ListRect(s);
    const float viewW = std::max(0.0f, track.right - track.left);
    maxScroll = s.renderer.MaxScrollXForPane(pane, FocusedPaneRect(s));
    if (maxScroll <= 0.0f || viewW <= 0.0f) return false;
    const float totalW = viewW + maxScroll;
    const float thumbW = std::max(28.0f * s.scale, viewW * (viewW / totalW));
    const float travel = std::max(1.0f, viewW - thumbW);
    const float thumbX = track.left + std::clamp(pane.scroll_x / maxScroll, 0.0f, 1.0f) * travel;
    track.top = track.bottom - 12.0f * s.scale;
    thumb = D2D1::RectF(thumbX, track.top, thumbX + thumbW, track.bottom);
    return true;
}

void RecordRecentOpen(AppState& s, const std::wstring& path,
                             app::PlaceItemKind kind) {
    s.places.RecordRecent(path, kind);
}
void FillPaneSlots(AppState& s, ui::WindowViewModel& vm) {
    D2D1_RECT_F content = s.renderer.ContentRect(
        static_cast<float>(s.compositor.Width()), static_cast<float>(s.compositor.Height()));
    std::vector<std::pair<app::Pane*, D2D1_RECT_F>> laid;
    std::vector<app::SplitterLayout> splitters;
    const float gap = 8.0f * s.scale;
    if (Root(s)) app::LayoutSplitTree(*Root(s), content, gap, laid, &splitters);
    vm.pane_slots.clear();
    vm.splitters.clear();
    s.splitterNodes.clear();
    vm.filter_editing = s.filterEditing;
    if (app::Tab* tab = ActiveTab(s)) {
        std::wstring kind, rest;
        if (app::ParsePulsePath(tab->current_path, &kind, &rest) && kind == L"settings") {
            vm.settings_open = true;
            vm.settings_page = app::SettingsController::PageFromName(rest);
            if (vm.settings_page == 10) app::PopulateShortcutSettings(vm, s.appPrefs, s.settings.shortcut_filter());
            if (vm.settings_page == 11) app::PopulateHomeQuickAccessSettings(vm, s.appPrefs);
            vm.settings_scroll = s.settings.scroll();
            vm.settings_terminal_shell = static_cast<int>(s.appPrefs.terminal_shell);
            vm.settings_terminal_display = s.appPrefs.terminal_display;
            vm.settings_launch_on_startup = s.appPrefs.launch_on_startup;
            vm.settings_text_compare = s.appPrefs.text_compare_enabled;
            vm.settings_close_last_tab_window = s.appPrefs.close_last_tab_window;
            vm.settings_keep_running = s.appPrefs.keep_running_on_close;
            vm.settings_show_hidden_files = s.appPrefs.show_hidden_files;
            vm.settings_show_protected_os_files = s.appPrefs.show_protected_os_files;
            vm.settings_search_pinyin = s.appPrefs.search_pinyin;
            vm.settings_global_search_enabled = s.appPrefs.global_search_enabled;
            vm.settings_global_search_capturing = s.settings.global_search_hotkey_capturing();
            vm.settings_global_search_hotkey = s.settings.GlobalSearchHotkeyText();
            vm.settings_global_search_error = s.settings.global_search_error();
            vm.settings_content_status = ContentIndexStatusText(s);
            vm.settings_expanded = s.settingsExpanded;
            vm.settings_theme = s.EffectiveThemeMode() == ui::ThemeMode::Light ? 1 : s.EffectiveThemeMode() == ui::ThemeMode::Dark ? 2 : 0;
            const auto content_config = s.contentSearch.GetConfig();
            const auto content_status = s.contentSearch.GetStatus();
            vm.settings_content_paused = content_status.paused;
            vm.settings_content_instant = s.contentSearch.InstantMode();
            wchar_t content_summary[160]{};
            swprintf_s(content_summary,l10n::Get(l10n::StringId::SettingsContentSummaryFormat).c_str(),
                static_cast<unsigned long long>(content_config.roots.size()),static_cast<unsigned long long>(content_status.indexed_files));
            vm.settings_content_summary=content_summary;
            if (vm.settings_content_instant) vm.settings_content_summary = l10n::Get(l10n::StringId::ContentInstantReady);
            for (const auto& root : content_config.roots) {
                ui::WindowViewModel::ContentFolderView folder;
                folder.path = root.path;
                folder.error=content_status.error!=0;
                folder.status = l10n::Get(folder.error ? l10n::StringId::SettingsUnavailable :
                    content_status.paused ? l10n::StringId::ContentIndexPaused : l10n::StringId::ContentIndexBuilding);
                for (const auto& status : content_status.root_status) if (status.path == root.path) {
                    folder.error = status.error != 0 || !status.available;
                    folder.status = l10n::Get(folder.error ? l10n::StringId::SettingsUnavailable :
                        content_status.paused ? l10n::StringId::ContentIndexPaused :
                        status.indexing ? l10n::StringId::ContentIndexBuilding : l10n::StringId::ContentIndexReady);
                    if (status.error) folder.status += L" (" + std::to_wstring(status.error) + L")";
                    break;
                }
                if (vm.settings_content_instant) { folder.error = false; folder.status = l10n::Get(l10n::StringId::ContentInstantReady); }
                vm.settings_content_folders.push_back(std::move(folder));
            }
            vm.settings_open_folders = s.appPrefs.open_folders_in_pulse;
            vm.settings_take_over_win_e = s.appPrefs.take_over_win_e;
            vm.settings_take_over_this_pc = s.appPrefs.take_over_this_pc;
            vm.settings_explorer_takeover = s.appPrefs.experimental_explorer_takeover;
            vm.settings_file_dialog_takeover = s.appPrefs.foreground_file_dialog_takeover;
            vm.settings_file_dialog_bridge = s.appPrefs.file_dialog_bridge_registered;
            vm.settings_system_pending = s.systemIntegration.pending();
            vm.settings_system_status = vm.settings_system_pending
                ? l10n::Get(l10n::StringId::SettingsSystemApplying) : s.systemIntegration.error();
            if (!vm.settings_system_pending && vm.settings_system_status.empty() &&
                (vm.settings_open_folders || vm.settings_take_over_win_e || vm.settings_take_over_this_pc) &&
                !(vm.settings_open_folders && vm.settings_take_over_win_e && vm.settings_take_over_this_pc))
                vm.settings_system_status = l10n::Get(l10n::StringId::SettingsDefaultManagerPartial);
            vm.settings_blank_click_go_back = s.appPrefs.blank_click_go_back;
            vm.settings_lock_window_size = s.appPrefs.lock_window_size;
            vm.settings_new_tab_home = s.appPrefs.new_tab_home;
            vm.settings_external_open_mode = static_cast<int>(s.appPrefs.external_open_mode);
            vm.settings_change_tracking = s.appPrefs.change_tracking_enabled;
            vm.settings_change_days = s.appPrefs.change_tracking_days;
            vm.settings_row_height = s.appPrefs.row_height;
            vm.settings_text_render = s.appPrefs.text_render;
            vm.settings_language = s.appPrefs.language == L"zh-CN" ? 1
                : s.appPrefs.language == L"en-US" ? 2 : 0;
            wchar_t version_text[128]{};
            swprintf_s(version_text,
                l10n::Get(l10n::StringId::VersionFormat).c_str(), PULSE_VERSION_STRING);
            vm.settings_version = version_text;
            wchar_t build_text[256]{};
            swprintf_s(build_text,
                l10n::Get(l10n::StringId::BuildIdFormat).c_str(), PULSE_BUILD_ID);
            vm.settings_build_id = build_text;
            vm.settings_diagnostics_exporting = s.settings.diagnostics_pending();
            vm.settings_show_performance = s.appPrefs.show_status_performance;
            vm.settings_index_service = s.index.Connected() && s.index.ServiceMode();
            vm.settings_index_installed = s.settings.service_installed();
            vm.settings_index_status = s.index.Status();
            vm.settings_index_migrating = s.settings.migration_pending();
            if (vm.settings_page == 8) {
                const auto transfer = GetSettingsTransferView();
                vm.settings_transfer_busy = transfer.busy;
                vm.settings_transfer_pending = transfer.pending;
                vm.settings_transfer_status = l10n::Get(transfer.busy ? l10n::StringId::SettingsTransferring :
                    transfer.pending ? l10n::StringId::SettingsTransferPending : l10n::StringId::SettingsTransferDesc);
            }
            if (vm.settings_page == 3) {
                vm.settings_about_rows = app::BuildAboutRows(vm.settings_index_service,
                                                             vm.settings_index_installed, s.scale);
            }
            if (vm.settings_page == 5) {
                auto& system_context = s.settings.SystemCtx();
                system_context.SetNotifyWindow(s.hwnd);
                system_context.SetPulseHidden(s.ctxMenuPrefs.HiddenCatalogKeys());
                system_context.EnsureLoaded();
                vm.settings_sysctx = system_context.View();
            }
            if (s.shot.active) {
                wchar_t simulated[2]{};
                if (GetEnvironmentVariableW(L"PULSE_TEST_INDEX_MIGRATING", simulated, 2) == 1 &&
                    simulated[0] == L'1') vm.settings_index_migrating = true;
            }
            if (vm.settings_index_migrating)
                vm.settings_index_status = l10n::Get(l10n::StringId::IndexMigrating);
            vm.settings_index_path = s.index.IndexPath();
            if (vm.settings_index_path.empty()) vm.settings_index_path = s.settings.index_storage_path();
            vm.settings_storage_pending = s.settings.migration_pending();
            vm.settings_configuration_path = s.settings.configuration_path();
            vm.settings_configuration_status = s.settings.configuration_storage_error();
            if (vm.settings_configuration_status.empty() && !s.settings.configuration_pending_path().empty())
                vm.settings_configuration_status = l10n::Get(l10n::StringId::StorageNextStartup) + s.settings.configuration_pending_path();
            vm.settings_index_storage_status = s.settings.index_storage_error();
            if (!vm.settings_index_service && vm.settings_index_storage_status.empty() && !s.settings.index_pending_path().empty())
                vm.settings_index_storage_status = l10n::Get(l10n::StringId::StorageNextStartup) + s.settings.index_pending_path();
            if (!vm.settings_index_service && !s.settings.index_storage_error().empty())
                vm.settings_index_status = s.settings.index_storage_error();
            if (vm.settings_page == 8 && !s.settings.error().empty())
                vm.settings_configuration_status = s.settings.error();
            vm.settings_index_error = s.settings.error();
            vm.settings_index_volumes.clear();
            vm.settings_index_excluded_paths = s.index.ExcludedPaths();
            vm.settings_network_roots.clear();
            auto index_volumes = s.index.Volumes();
            for (const auto& volume : index_volumes) {
                ui::IndexVolumeRowView row;
                row.id = volume.id;
                row.title = volume.label.empty()
                    ? l10n::Get(l10n::StringId::LocalDisk) : volume.label;
                if (!volume.mount_point.empty()) {
                    row.title += L" (" + volume.mount_point.substr(0, 2) + L")";
                }
                row.detail = volume.file_system.empty() ? L"NTFS" : volume.file_system;
                row.detail += L"  " + l10n::Get(volume.kind == index::VolumeKind::Removable
                    ? l10n::StringId::RemovableDisk : l10n::StringId::FixedDisk);
                const bool policy_excluded = volume.kind != index::VolumeKind::Fixed;
                if (volume.indexed_items && volume.enabled && !policy_excluded) {
                    wchar_t count[64]{};
                    swprintf_s(count, l10n::Get(l10n::StringId::ItemsCountFormat).c_str(),
                               static_cast<int>(volume.indexed_items));
                    row.detail += L"  ";
                    row.detail += count;
                }
                row.state = volume.kind == index::VolumeKind::Removable
                    ? l10n::Get(l10n::StringId::IndexRemovableExcluded) : volume.kind == index::VolumeKind::Other
                    ? l10n::Get(l10n::StringId::IndexDeviceUnavailable) : volume.state;
                row.badge_kind = policy_excluded ? ui::fluent::BadgeKind::Neutral : app::IndexVolumeBadgeKind(volume);
                row.checked = volume.enabled && !policy_excluded;
                row.enabled = vm.settings_index_service && volume.supported && !policy_excluded;
                row.pending = s.settings.VolumePending(volume.id);
                row.progress = policy_excluded ? 0 : volume.progress;
                vm.settings_index_volumes.push_back(std::move(row));
            }
            const auto network_roots = s.networkIndex.Roots();
            vm.settings_network_roots.reserve(network_roots.size());
            for (const auto& root : network_roots) {
                ui::NetworkRootRowView row;
                row.path = root.path;
                row.state = root.state;
                row.detail = root.error;
                row.online = root.online;
                row.building = root.building;
                vm.settings_network_roots.push_back(std::move(row));
            }
            if (s.shot.active && vm.settings_page == 1 && vm.settings_network_roots.empty()) {
                ui::NetworkRootRowView row;
                row.path = L"\\\\fileserver\\projects\\设计资料";
                row.state = L"已同步 128,420 项";
                row.online = true;
                vm.settings_network_roots.push_back(std::move(row));
            }
            static constexpr ipc::CtxMenuGroup kGroups[] = {
                ipc::CtxMenuGroup::Software, ipc::CtxMenuGroup::OpenWith,
                ipc::CtxMenuGroup::Share, ipc::CtxMenuGroup::System, ipc::CtxMenuGroup::Print
            };
            for (int g = 0; g < 5; ++g)
                vm.settings_group_on[g] = s.ctxMenuPrefs.GroupEnabled(kGroups[g]);
            vm.settings_group_on[5] = s.ctxMenuPrefs.BuiltinGroupEnabled();
            vm.settings_items.clear();
            vm.settings_items.reserve(s.ctxMenuPrefs.seen.size() + app::kBuiltinMenuItemCount);
            for (const auto& seen : s.ctxMenuPrefs.seen) {
                ui::SettingsRowView row;
                row.key = seen.key;
                row.text = seen.text;
                row.group = static_cast<int>(ipc::GroupOf(seen.category));
                row.on = s.ctxMenuPrefs.ItemEnabled(seen.key, seen.category, seen.from_com);
                vm.settings_items.push_back(std::move(row));
            }
            vm.settings_builtin_first = vm.settings_items.size();
            vm.settings_builtin_hidden = s.ctxMenuPrefs.builtin_hidden;
            vm.settings_context_tab = s.settings.ContextTab();
            for (int surface = 0; surface < static_cast<int>(app::BuiltinMenuSurface::Count); ++surface)
                vm.settings_builtin_order[surface] = s.ctxMenuPrefs.BuiltinOrder(static_cast<app::BuiltinMenuSurface>(surface));
            if (s.settings.menu_drag_live()) {
                vm.settings_menu_drag = s.settings.menu_drag_item();
                vm.settings_menu_drag_pos = s.settings.menu_drag_pos();
                vm.settings_menu_drag_grab = s.settings.menu_drag_grab();
            }
            for (int index = 0; index < app::kBuiltinMenuItemCount; ++index) {
                const auto item = static_cast<app::BuiltinMenuItem>(index);
                ui::SettingsRowView row;
                row.key = app::BuiltinMenuKey(item);
                row.text = app::BuiltinMenuLabel(item);
                row.group = 5;
                row.on = s.ctxMenuPrefs.BuiltinItemEnabled(item);
                vm.settings_items.push_back(std::move(row));
            }
            if (vm.status.status_text.empty())
                vm.status.status_text = l10n::Get(l10n::StringId::Settings);

            vm.dup_scope = static_cast<int>(s.duplicateScan.scope);
            vm.dup_skip_small_files = s.duplicateScan.skip_small_files;
            vm.dup_folder = s.duplicateScan.folder_path;
            vm.dup_min_size = s.duplicateScan.minimum_file_bytes <= 1024 ? 0
                : s.duplicateScan.minimum_file_bytes <= 1024ull * 1024ull ? 1 : 2;
            vm.dup_scanning = s.duplicateScan.scanning;
            vm.dup_hint = l10n::Get(l10n::StringId::DupHint);
            if (vm.settings_page == 4) {
            const auto& volumes = s.dup_volume_cache;
            vm.dup_drives.clear();
            vm.dup_drives.reserve(volumes.size());
            std::wstring selected_drive =
                app::DuplicateScanSession::NormalizeDriveRoot(s.duplicateScan.drive_root);
            if (selected_drive.empty()) {
                for (const auto& volume : volumes) {
                    if (volume.mount_point.empty()) continue;
                    selected_drive =
                        app::DuplicateScanSession::NormalizeDriveRoot(volume.mount_point);
                    break;
                }
            }
            for (const auto& volume : volumes) {
                if (volume.mount_point.empty()) continue;
                ui::DuplicateDriveView row;
                row.root = app::DuplicateScanSession::NormalizeDriveRoot(volume.mount_point);
                row.label = row.root.size() >= 2 ? row.root.substr(0, 2) : row.root;
                if (!volume.label.empty()) {
                    row.label += L" ";
                    row.label += volume.label;
                }
                row.selected = CompareStringOrdinal(row.root.c_str(), -1,
                    selected_drive.c_str(), -1, TRUE) == CSTR_EQUAL;
                vm.dup_drives.push_back(std::move(row));
            }
            const auto roots = app::DuplicateScanSession::ResolveRoots(
                s.duplicateScan.scope, s.duplicateScan.folder_path,
                s.duplicateScan.drive_root.empty() ? selected_drive : s.duplicateScan.drive_root,
                volumes);
            vm.dup_can_scan = s.duplicateScan.scope == app::DuplicateScanScope::Folder ||
                              !roots.empty();
            vm.dup_show_progress = s.duplicateScan.scanning;
            vm.dup_progress_indeterminate =
                s.duplicateScan.phase == index::ContentSearchPhase::Enumerating ||
                s.duplicateScan.total_files == 0;
            vm.dup_progress_value = s.duplicateScan.total_files
                ? static_cast<float>(s.duplicateScan.scanned_files) /
                  static_cast<float>(s.duplicateScan.total_files)
                : 0.0f;
            vm.dup_animation = static_cast<float>(
                std::fmod(static_cast<double>(GetTickCount64()), 1952.0) / 1952.0);
            std::wstring root_label = s.duplicateScan.current_root;
            if (root_label.size() >= 2 && root_label[1] == L':')
                root_label = root_label.substr(0, 2);
            if (root_label.empty() && s.duplicateScan.scope == app::DuplicateScanScope::Drive)
                root_label = s.duplicateScan.drive_root.size() >= 2
                    ? s.duplicateScan.drive_root.substr(0, 2) : s.duplicateScan.drive_root;
            wchar_t status[192]{};
            if (s.duplicateScan.phase == index::ContentSearchPhase::Hashing &&
                s.duplicateScan.total_files) {
                swprintf_s(status, l10n::Get(l10n::StringId::DupHashingFormat).c_str(),
                           format::GroupedInt(s.duplicateScan.scanned_files).c_str(),
                           format::GroupedInt(s.duplicateScan.total_files).c_str());
            } else {
                swprintf_s(status, l10n::Get(l10n::StringId::DupListingFormat).c_str(),
                           root_label.empty() ? L"—" : root_label.c_str(),
                           format::GroupedInt(s.duplicateScan.scanned_files).c_str());
            }
            vm.dup_status = status;
            wchar_t speed[128]{};
            if (s.duplicateScan.phase == index::ContentSearchPhase::Hashing) {
                wchar_t mb[32]{};
                swprintf_s(mb, L"%.1f", s.duplicateScan.megabytes_per_second);
                swprintf_s(speed, l10n::Get(l10n::StringId::DupHashSpeedFormat).c_str(),
                           mb, format::GroupedInt(static_cast<uint64_t>(
                               s.duplicateScan.files_per_second + 0.5)).c_str());
            } else {
                swprintf_s(speed, l10n::Get(l10n::StringId::DupFilesPerSecFormat).c_str(),
                           format::GroupedInt(static_cast<uint64_t>(
                               s.duplicateScan.files_per_second + 0.5)).c_str());
            }
            vm.dup_speed = speed;
            vm.dup_empty.clear();
            if (!s.duplicateScan.scanning && s.duplicateScan.completed) {
                if (s.duplicateScan.groups.empty() &&
                    s.duplicateScan.error == ERROR_SUCCESS)
                    vm.dup_empty = l10n::Get(l10n::StringId::DupNoResults);
                if (s.duplicateScan.truncated)
                    vm.dup_empty = l10n::Get(l10n::StringId::DupTruncated);
                if (s.duplicateScan.error != ERROR_SUCCESS &&
                    s.duplicateScan.error != ERROR_CANCELLED) {
                    wchar_t error[64]{};
                    swprintf_s(error, l10n::Get(l10n::StringId::ErrorCodeFormat).c_str(),
                               s.duplicateScan.error);
                    vm.dup_empty = error;
                }
            }
            if (s.dup_view_epoch != s.duplicateScan.result_epoch ||
                s.dup_view_language != s.appPrefs.language) {
                RefreshDuplicateGroupViews(s);
            }
            vm.dup_groups = s.dup_view_cache;
            const size_t extras = s.duplicateScan.ExtraCount();
            vm.dup_show_delete_all = extras > 0 && !s.duplicateScan.scanning;
            if (vm.dup_show_delete_all) {
                vm.dup_delete_all = l10n::Get(l10n::StringId::DupDeleteAllExtras);
                vm.dup_delete_all += L" (";
                vm.dup_delete_all += format::GroupedInt(extras) + L")";
            }
            }
        }
    }
    for (const auto& sp : splitters) {
        ui::SplitterView view;
        view.hit_rect = sp.hit_rect;
        view.parent_bounds = sp.parent_bounds;
        view.vertical = (sp.orientation == app::SplitOrientation::Vertical);
        vm.splitters.push_back(view);
        s.splitterNodes.push_back(sp.node);
    }
    for (size_t i = 0; i < laid.size(); ++i) {
        ui::PaneSlotView slot;
        slot.rect = laid[i].second;
        app::Pane* p = laid[i].first;
        slot.focused = (p == s.pane);
        slot.target = (p && p == s.targetPane);
        if (p) {
            // BuildWindowViewModel already populated the focused pane. Reuse
            // it instead of rebuilding all snapshot-derived data twice.
            if (slot.focused) slot.pane = vm.pane;
            else FillAppPaneViewModel(s, slot.pane, *p);
            slot.pane.row_action_mask = app::RowActionMask(s.ctxMenuPrefs.builtin_hidden,
                s.ctxMenuPrefs.BuiltinOrder(app::BuiltinMenuSurface::RowButtons));
            if (app::Tab* tab = p->ActiveTab()) {
                FillChangePane(s, *tab, slot.pane, slot.rect);
                for (const auto& cutPath : s.cutPaths) {
                    if (fs::ParentPath(cutPath) != tab->current_path) continue;
                    const size_t slash = cutPath.find_last_of(L"\\/");
                    slot.pane.cut_names.insert(slash == std::wstring::npos
                        ? cutPath : cutPath.substr(slash + 1));
                }
            }
            if (static_cast<int>(i) == s.hoverPaneIndex) slot.pane.hover_index = s.hoverRow;
            if (s.stripResizing && static_cast<int>(i) == s.stripResizePane)
                slot.pane.column_strip.resize_column = s.stripResizeColumn;
            if (s.stripHScrolling && static_cast<int>(i) == s.stripResizePane)
                slot.pane.column_strip.hscroll_pressed = true;
            if (static_cast<int>(i) == s.dropPaneIndex) {
                slot.pane.drop_target_index = s.dropRow;
                slot.pane.header_drop = s.dropHeader;
            }
            if (slot.focused) slot.pane.rename_index = s.renameIndex;
        }
        vm.pane_slots.push_back(std::move(slot));
    }
}
// ---------------------------------------------------------------------------
// Staging tray card deck: display entries (newest batch first) + eased poses.
// ---------------------------------------------------------------------------

// Deck window size: as many cards as the tray panel width fits at the
// current icon size without breaking the max-50%-overlap rule; anything
// beyond that stays behind the +N overflow and the wheel paged window.
int TrayDeckCap(const AppState& s) {
    return s.renderer.TrayDeckCapacity(static_cast<float>(s.compositor.Width()));
}


// Cyclic window into the newest-first item list: the card at `offset` is on
// top, the following ones sit underneath, wrapping around the end so the
// stack can be flipped through endlessly.
std::vector<TrayDeckEntry> TrayDeckEntries(const app::StagingTray& tray, size_t offset,
                                                  size_t cap) {
    const auto& batches = tray.batches();
    size_t total = 0;
    for (const auto& batch : batches) total += batch.items.size();
    std::vector<TrayDeckEntry> out;
    const size_t count = std::min(cap, total);
    if (!count) return out;
    out.reserve(count);
    size_t batch = batches.size() - 1;
    size_t sub = offset % total;
    while (sub >= batches[batch].items.size()) {
        sub -= batches[batch].items.size();
        --batch;
    }
    // Walk only the visible cyclic window; item pointers remain owned by the tray.
    while (out.size() < count) {
        const auto& items = batches[batch].items;
        if (sub == items.size()) {
            batch = batch ? batch - 1 : batches.size() - 1;
            sub = 0;
            continue;
        }
        out.push_back({static_cast<int>(batch), static_cast<int>(sub), &items[sub]});
        ++sub;
    }
    return out;
}

int TrayItemTotalCount(const app::StagingTray& tray) {
    int n = 0;
    for (const auto& b : tray.batches()) n += static_cast<int>(b.items.size());
    return n;
}

// Extended-length prefixes leak into tooltips otherwise: \\?\C:\x -> C:\x.
std::wstring TrayDisplayPath(const std::wstring& path) {
    return pulse::path::FriendlyPathText(path);
}

std::wstring TrayItemName(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

// Display index of the tray card under the cursor. Hovering a card's × badge
// (TrayItemRemove) still counts as hovering that card, so the raise pose and
// the badge stay put instead of oscillating.
int TrayDeckHoverIndex(const AppState& s) {
    if (s.hoverRegion == static_cast<int>(ui::HitTestResult::TrayCard))
        return s.hoverControlIndex;
    if (s.hoverRegion == static_cast<int>(ui::HitTestResult::TrayItemRemove)) {
        const auto entries = TrayDeckEntries(s.tray, static_cast<size_t>(TrayStackTop(s)),
                                             static_cast<size_t>(TrayDeckCap(s)));
        for (int i = 0; i < static_cast<int>(entries.size()); ++i) {
            if (entries[static_cast<size_t>(i)].batch == s.hoverControlIndex &&
                entries[static_cast<size_t>(i)].sub == s.hoverSubIndex)
                return i;
        }
    }
    return -1;
}

// ---------------------------------------------------------------------------
// Details panel helpers: star shortcuts, byte/time formatting, size walk.
// ---------------------------------------------------------------------------
// Starred projects are path records in places.json, not copies or .lnk shortcuts.
void RefreshStarredViews(AppState& s) {
    ForEachPane(s, [&](app::Pane& pane) {
        app::Tab* tab = pane.ActiveTab();
        if (!tab) return;
        std::wstring kind;
        if (app::ParsePulsePath(tab->current_path, &kind, nullptr) && kind == L"starred")
            LoadVirtualView(s, *tab, tab->current_path);
    });
}

void RefreshRecentViews(AppState& s) {
    ForEachPane(s, [&](app::Pane& pane) {
        app::Tab* tab = pane.ActiveTab();
        if (!tab) return;
        std::wstring kind;
        if (app::ParsePulsePath(tab->current_path, &kind, nullptr) && kind == L"recent")
            LoadVirtualView(s, *tab, tab->current_path);
    });
}

bool IsRecycleTab(const app::Tab* tab) {
    std::wstring kind;
    return tab && app::ParsePulsePath(tab->current_path, &kind, nullptr) && kind == L"recycle";
}

std::wstring RecycleOccupancyText(const fs::RecycleBinInfo& info) {
    if (!info.valid) return {};
    wchar_t buf[96]{};
    swprintf_s(buf, l10n::Get(l10n::StringId::RecycleOccupancyFormat).c_str(),
               std::to_wstring(info.items).c_str(),
               pulse::format::ByteSize(info.bytes).c_str());
    return buf;
}

void ApplyRecycleOccupancy(AppState& s) {
    const std::wstring detail = RecycleOccupancyText(s.recycle_info);
    for (auto& entry : s.sidebar.quick_access) {
        if (entry.path == app::MakeRecyclePath()) {
            entry.detail = detail;
            break;
        }
    }
    ForEachPane(s, [&](app::Pane& pane) {
        app::Tab* tab = pane.ActiveTab();
        if (!IsRecycleTab(tab)) return;
        tab->SetBannerTitle(app::BannerType::Other, l10n::Get(l10n::StringId::RecycleBin));
        tab->banner_message = detail;
    });
}

void RequestRecycleOccupancy(AppState& s, uint64_t listing_generation) {
    const HWND hwnd = s.hwnd;
    auto info = std::make_shared<fs::RecycleBinInfo>();
    s.worker.EnqueueIo([info] { fs::QueryRecycleBinInfo(*info); }, [info, hwnd, listing_generation] {
        auto payload = std::make_unique<fs::RecycleBinInfo>(*info);
        if (hwnd && PostMessageW(hwnd, WM_RECYCLE_INFO, static_cast<WPARAM>(listing_generation),
                                reinterpret_cast<LPARAM>(payload.get())))
            payload.release();
    });
}

bool ApplyQueriedRecycleInfo(AppState& s, const fs::RecycleBinInfo& info) {
    if (!info.valid) return false;
    // Shell often reports the pre-mutation count for a second or two. Keep the
    // optimistic occupancy until a query actually moves off that baseline.
    if (s.recycle_info_guard &&
        info.items == s.recycle_ignore_items &&
        s.recycle_info.valid &&
        s.recycle_info.items != s.recycle_ignore_items)
        return false;
    s.recycle_info = info;
    if (info.items != s.recycle_ignore_items)
        s.recycle_info_guard = false;
    ApplyRecycleOccupancy(s);
    return true;
}

void RefreshRecycleViews(AppState& s, bool query_occupancy) {
    RefreshPath(s, app::MakeRecyclePath());
    if (query_occupancy) RequestRecycleOccupancy(s);
}

void ScheduleRecycleRefresh(AppState& s) {
    s.recycle_ignore_items = s.recycle_info.valid ? s.recycle_info.items : 0;
    s.recycle_info_guard = true;
    s.recycle_refresh_left = 3;
    const ULONGLONG now = GetTickCount64();
    if (s.recycle_refresh_at == 0)
        s.recycle_refresh_at = now + 300;
}

void BumpRecycleOccupancy(AppState& s, int64_t delta) {
    if (!s.recycle_info.valid) {
        s.recycle_info.valid = true;
        s.recycle_info.items = 0;
        s.recycle_info.bytes = 0;
    }
    if (delta > 0) {
        s.recycle_info.items += static_cast<uint64_t>(delta);
    } else if (delta < 0) {
        const uint64_t sub = static_cast<uint64_t>(-delta);
        s.recycle_info.items = s.recycle_info.items > sub ? s.recycle_info.items - sub : 0;
        if (s.recycle_info.items == 0) s.recycle_info.bytes = 0;
    }
    ApplyRecycleOccupancy(s);
}

void ClearRecycleOccupancy(AppState& s) {
    s.recycle_info.valid = true;
    s.recycle_info.items = 0;
    s.recycle_info.bytes = 0;
    ApplyRecycleOccupancy(s);
}

bool PumpRecycleRefresh(AppState& s, ULONGLONG now) {
    if (s.recycle_refresh_left <= 0 || s.recycle_refresh_at == 0 || now < s.recycle_refresh_at)
        return false;
    RefreshRecycleViews(s, true);
    --s.recycle_refresh_left;
    if (s.recycle_refresh_left > 0)
        s.recycle_refresh_at = now + (s.recycle_refresh_left == 2 ? 900ull : 1600ull);
    else
        s.recycle_refresh_at = 0;
    return true;
}

bool ToggleStarred(AppState& s, const std::wstring& target,
                          app::PlaceItemKind kind) {
    if (target.empty() || fs::IsVirtualPath(target)) return false;
    const bool on = s.places.ToggleStarred(target, kind);
    s.detailsStarred = on;
    RefreshStarredViews(s);
    InvalidateRect(s.hwnd, nullptr, FALSE);
    return on;
}

std::wstring DetailsAttributeText(DWORD attrs) {
    struct AttributeName { DWORD bit; const wchar_t* name; };
    const AttributeName values[] = {
        { FILE_ATTRIBUTE_READONLY, pulse::l10n::Get(pulse::l10n::StringId::AttrReadOnly).c_str() },
        { FILE_ATTRIBUTE_HIDDEN, pulse::l10n::Get(pulse::l10n::StringId::AttrHidden).c_str() },
        { FILE_ATTRIBUTE_SYSTEM, pulse::l10n::Get(pulse::l10n::StringId::AttrSystem).c_str() },
        { FILE_ATTRIBUTE_COMPRESSED, pulse::l10n::Get(pulse::l10n::StringId::AttrCompressed).c_str() },
        { FILE_ATTRIBUTE_ENCRYPTED, pulse::l10n::Get(pulse::l10n::StringId::AttrEncrypted).c_str() },
        { FILE_ATTRIBUTE_REPARSE_POINT, pulse::l10n::Get(pulse::l10n::StringId::AttrReparse).c_str() },
    };
    std::wstring result;
    for (const auto& value : values) {
        if (!(attrs & value.bit)) continue;
        if (!result.empty()) result += pulse::l10n::Get(pulse::l10n::StringId::ListSeparator);
        result += value.name;
    }
    return result.empty() ? pulse::l10n::Get(pulse::l10n::StringId::AttrNormal).c_str() : result;
}

namespace {
// CSS-style cubic-bezier easing (x1, y1, x2, y2) evaluated at time t.
float CubicBezier(float x1, float y1, float x2, float y2, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    auto bx = [&](float u) {
        const float v = 1.0f - u;
        return 3.0f * v * v * u * x1 + 3.0f * v * u * u * x2 + u * u * u;
    };
    auto by = [&](float u) {
        const float v = 1.0f - u;
        return 3.0f * v * v * u * y1 + 3.0f * v * u * u * y2 + u * u * u;
    };
    float lo = 0.0f, hi = 1.0f, u = t;
    for (int i = 0; i < 24; ++i) {
        u = (lo + hi) * 0.5f;
        if (bx(u) < t) lo = u; else hi = u;
    }
    return by(u);
}

constexpr float kTrayThrowOutMs = 140.0f;
constexpr float kTrayThrowBackMs = 220.0f;
constexpr float kTraySpringMs = 420.0f;
constexpr float kTrayTumbleMs = 560.0f;
constexpr float kTrayPuffMs = 620.0f;
constexpr float kTrayFadeMs = 140.0f;

void StartTrayMotion(AppState::TrayCardAnim& a, AppState::TrayMotion motion, double now) {
    a.motion = motion;
    a.motion_started = now;
    a.from_fly = a.fly;
    a.from_dx = a.dx;
    a.from_dy = a.dy;
    a.from_angle = a.angle;
}

// Advance throw / spring motion. Returns true while still moving.
bool AdvanceTrayMotion(AppState::TrayCardAnim& a, double now) {
    using M = AppState::TrayMotion;
    const float ms = static_cast<float>(now - a.motion_started);
    switch (a.motion) {
    case M::None:
        return false;
    case M::ThrowOut: {
        const float t = ms / kTrayThrowOutMs;
        const float e = CubicBezier(0.3f, 0.6f, 0.4f, 1.0f, t);
        a.fly = a.from_fly + (a.to_fly - a.from_fly) * e;
        a.dx = a.from_dx * (1.0f - e);
        a.dy = a.from_dy + (a.to_dy - a.from_dy) * e;
        a.angle = a.from_angle + (a.to_angle - a.from_angle) * e;
        if (t >= 1.0f) StartTrayMotion(a, M::ThrowBack, now);
        return true;
    }
    case M::ThrowBack:
    case M::Spring: {
        const bool back = a.motion == M::ThrowBack;
        const float t = ms / (back ? kTrayThrowBackMs : kTraySpringMs);
        const float e = back ? CubicBezier(0.2f, 0.9f, 0.25f, 1.08f, t)
                             : CubicBezier(0.2f, 1.4f, 0.4f, 1.0f, t);
        a.fly = a.from_fly * (1.0f - e);
        a.dx = a.from_dx * (1.0f - e);
        a.dy = a.from_dy * (1.0f - e);
        a.angle = a.from_angle * (1.0f - e);
        if (t >= 1.0f) {
            a.motion = M::None;
            a.fly = a.dx = a.dy = a.angle = 0.0f;
            return false;
        }
        return true;
    }
    }
    return false;
}

std::wstring TrayFolderOf(const std::wstring& path) {
    const std::wstring shown = TrayDisplayPath(path);
    const size_t slash = shown.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return L"";
    if (slash == 2 && shown.size() > 1 && shown[1] == L':') return shown.substr(0, 3);
    return shown.substr(0, slash);
}
} // namespace

double TrayAnimationNow() {
    return std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

int TrayStackTop(const AppState& s) {
    const int total = TrayItemTotalCount(s.tray);
    return total > 0 ? ((s.trayDeckOffset % total) + total) % total : 0;
}

// Send the top card to the back of the stack: it flies out toward `dir`
// (+1 right, -1 left) from its current gesture pose, then settles under the
// stack. dx/dy are the release offset in DIPs (0 for wheel / button).
void ThrowTrayTop(AppState& s, float dir, float dx, float dy) {
    const int total = TrayItemTotalCount(s.tray);
    if (total < 2) return;
    const auto entries = TrayDeckEntries(s.tray, static_cast<size_t>(TrayStackTop(s)), 1);
    if (entries.empty()) return;
    const double now = TrayAnimationNow();
    AppState::TrayCardAnim& a = s.trayCards[entries.front().item->path];
    a.dx = dx;
    a.dy = dy;
    a.angle = dx * 0.07f;
    StartTrayMotion(a, AppState::TrayMotion::ThrowOut, now);
    a.to_fly = (dir < 0.0f ? -1.0f : 1.0f) * 1.18f;
    a.to_dy = dy;
    a.to_angle = (dir < 0.0f ? -1.0f : 1.0f) * 16.0f;
    s.trayDeckOffset = (TrayStackTop(s) + 1) % total;
    if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
}

// End a press-and-hold on the top card. A far or fast enough fling sends
// the card to the back; anything else springs it home. commit=false (lost
// capture) always springs back.
void ReleaseTrayDrag(AppState& s, bool commit) {
    AppState::TrayDrag drag = s.trayDrag;
    s.trayDrag = AppState::TrayDrag{};
    if (!drag.active) return;
    float vx = drag.vx;
    if (TrayAnimationNow() - drag.last_t > 80) vx = 0.0f; // stopped before letting go
    const bool fling = std::abs(drag.dx) > 70.0f || std::abs(vx) > 0.55f;
    if (commit && fling && TrayItemTotalCount(s.tray) > 1) {
        const float dir = std::abs(drag.dx) > 8.0f ? (drag.dx < 0.0f ? -1.0f : 1.0f)
                                                    : (vx < 0.0f ? -1.0f : 1.0f);
        ThrowTrayTop(s, dir, drag.dx, drag.dy * 0.35f);
        return;
    }
    const auto found = s.trayCards.find(drag.path);
    if (found != s.trayCards.end()) {
        AppState::TrayCardAnim& a = found->second;
        a.dx = drag.dx;
        a.dy = drag.dy * 0.35f;
        a.angle = drag.dx * 0.07f;
        StartTrayMotion(a, AppState::TrayMotion::Spring, TrayAnimationNow());
    }
    if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
}

// Bring the last card back on top: it drops in from above.
void TrayStepBack(AppState& s) {
    const int total = TrayItemTotalCount(s.tray);
    if (total < 2) return;
    s.trayDeckOffset = (TrayStackTop(s) + total - 1) % total;
    const auto entries = TrayDeckEntries(s.tray, static_cast<size_t>(s.trayDeckOffset), 1);
    if (!entries.empty()) s.trayRaisePath = entries.front().item->path;
    if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
}

// Smoke burst at the top card's close badge (renderer anchors it).
void SpawnTrayPuffs(AppState& s) {
    const double now = TrayAnimationNow();
    uint32_t seed = static_cast<uint32_t>(GetTickCount64()) * 2654435761u;
    auto frand = [&seed]() {
        seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
        return static_cast<float>(seed & 0xFFFFFF) / 16777216.0f;
    };
    for (int i = 0; i < 10; ++i) {
        AppState::TrayPuff p;
        p.start = now + static_cast<double>(frand() * 60.0f);
        p.angle = static_cast<float>(i) / 10.0f * 6.2831853f + frand() * 0.5f;
        p.dist = 16.0f + frand() * 16.0f;
        p.size = 0.8f + frand() * 0.9f;
        s.trayPuffs.push_back(p);
    }
}

// Tell the next tick how the currently visible cards of `paths` should
// leave: a stationary fade for both clear and a single dismissal.
void MarkTrayExit(AppState& s, const std::vector<std::wstring>& paths, bool clearing) {
    if (clearing) {
        s.trayPuffs.clear();
        const double now = TrayAnimationNow();
        for (auto& [path, anim] : s.trayCards) {
            s.trayExitHints[path] = { AppState::TrayExit::Fade, 0 };
            anim.motion = AppState::TrayMotion::None;
            if (anim.ghost) {
                anim.exit = AppState::TrayExit::Fade;
                anim.exit_started = now;
                anim.exit_delay = 0;
                anim.exit_opacity = anim.opacity;
            }
        }
        return;
    }
    for (const auto& path : paths) {
        s.trayExitHints[path] = { AppState::TrayExit::Fade, 0 };
        if (const auto it = s.trayCards.find(path); it != s.trayCards.end())
            it->second.motion = AppState::TrayMotion::None;
    }
}

// Per-frame stack animation on the 16 ms UI timer. Returns true while
// anything is still moving (caller invalidates).
bool TickTrayDeck(AppState& s, double now) {
    using M = AppState::TrayMotion;
    using X = AppState::TrayExit;
    const bool animate = s.renderer.MotionEnabled() && !s.shot_high_contrast;
    bool dirty = false;
    const float elapsed = s.trayLastTick
        ? static_cast<float>(std::clamp(now - s.trayLastTick, 0.0, 100.0)) : 16.0f;
    s.trayLastTick = now;
    auto ease = [&dirty, elapsed, animate](float& cur, float target, float k) {
        if (!animate) {
            cur = target;
            return;
        }
        const float timed_k = 1.0f - std::pow(1.0f - k, std::min(elapsed, 100.0f) / 16.0f);
        if (std::abs(target - cur) > 0.0015f) {
            cur += (target - cur) * timed_k;
            dirty = true;
        }
        else if (cur != target) { cur = target; dirty = true; }
    };

    ease(s.trayOpen, s.dropTray ? 1.0f : 0.0f, 0.20f);

    // A fresh collect always brings the newest item to the top.
    const int total = TrayItemTotalCount(s.tray);
    const int top = TrayStackTop(s);
    if (top != s.trayDeckOffset) { s.trayDeckOffset = top; dirty = true; }
    const bool grew = total > static_cast<int>(s.trayDeckLastTotal);
    if (grew && s.trayDeckOffset != 0) { s.trayDeckOffset = 0; dirty = true; }
    s.trayDeckLastTotal = static_cast<size_t>(total);

    const auto entries = TrayDeckEntries(s.tray, static_cast<size_t>(s.trayDeckOffset),
                                         static_cast<size_t>(TrayDeckCap(s)));
    const int n = static_cast<int>(entries.size());
    const int hovered = TrayDeckHoverIndex(s);
    const bool stackHot = hovered >= 0 || s.trayDrag.active;
    // Preserve the stack's pose while its cards fade after clearing.
    if (total > 0) ease(s.traySpread, stackHot ? 1.0f : 0.0f, 0.20f);
    else if (!animate || s.trayCards.empty()) s.traySpread = 0.0f;

    std::unordered_set<std::wstring> live;
    live.reserve(entries.size() * 2);
    for (int i = 0; i < n; ++i) {
        const TrayDeckEntry& entry = entries[static_cast<size_t>(i)];
        const app::TrayItem& item = *entry.item;
        live.insert(item.path);
        auto [it, inserted] = s.trayCards.try_emplace(item.path);
        AppState::TrayCardAnim& a = it->second;
        if (!inserted && a.ghost && a.exit != X::Return) {
            a = AppState::TrayCardAnim{};
            inserted = true;
        }
        if (inserted || a.ghost) {
            a.ghost = false;
            a.depth = static_cast<float>(i);
            a.appear = 1.0f;
            // A fresh collect drops in on top; cards revealed underneath
            // start hidden behind the stack (depth 3) and rise into place.
            if (i == 0 && grew) { a.appear = 0.0f; a.depth = 0.0f; }
            else if (i > 0) a.depth = 3.0f;
        }
        if (item.path == s.trayRaisePath) {
            a.appear = 0.0f;
            a.depth = 0.0f;
            a.motion = M::None;
            a.fly = a.dx = a.dy = a.angle = 0.0f;
        }
        if (a.name.empty()) a.name = TrayItemName(item.path);
        if (a.folder.empty()) a.folder = TrayFolderOf(item.path);
        a.attrs = item.attrs;
        a.is_dir = item.is_dir;
        a.missing = !item.exists;
        a.metadata_pending = item.metadata_state == app::TrayMetadataState::Pending ||
            item.metadata_state == app::TrayMetadataState::Resolving;
        a.metadata_unavailable = item.metadata_state == app::TrayMetadataState::Unavailable;
        a.size = item.size;
        a.cut = entry.batch >= 0 && entry.batch < static_cast<int>(s.tray.batches().size()) &&
                s.tray.batches()[static_cast<size_t>(entry.batch)].move_intent;
        a.shrink = 1.0f;
        if (!animate) {
            a.motion = M::None;
            a.fly = a.dx = a.dy = a.angle = 0.0f;
        }
        if (s.trayDrag.active && s.trayDrag.path == item.path) {
            a.motion = M::None;
            a.fly = 0.0f;
            a.dx = s.trayDrag.dx;
            a.dy = s.trayDrag.dy * 0.35f;
            a.angle = s.trayDrag.dx * 0.07f;
            dirty = true;
        } else if (AdvanceTrayMotion(a, now)) {
            dirty = true;
        }
        if (a.motion != M::ThrowOut) ease(a.depth, static_cast<float>(i), 0.20f);
        ease(a.appear, 1.0f, 0.16f);
        ease(a.hover, i == 0 && hovered == 0 && !s.trayDrag.active ? 1.0f : 0.0f, 0.28f);
        ease(a.opacity, 1.0f, 0.25f);
    }
    s.trayRaisePath.clear();

    // Cards that left the window play their exit, then are dropped.
    size_t ghosts = 0;
    for (auto it = s.trayCards.begin(); it != s.trayCards.end();) {
        if (live.count(it->first)) { ++it; continue; }
        if (!animate) {
            it = s.trayCards.erase(it);
            continue;
        }
        AppState::TrayCardAnim& a = it->second;
        if (!a.ghost) {
            a.ghost = true;
            a.exit_started = now;
            a.exit_opacity = a.opacity;
            a.exit_delay = 0;
            const auto hint = s.trayExitHints.find(it->first);
            if (hint != s.trayExitHints.end()) {
                a.exit = hint->second.exit;
                a.exit_delay = hint->second.delay;
            } else {
                // Still staged but outside the window: it was sent to the back.
                bool staged = false;
                for (const auto& b : s.tray.batches())
                    for (const auto& item : b.items)
                        if (item.path == it->first) staged = true;
                a.exit = staged ? X::Return : X::Fade;
            }
            if (a.exit == X::Tumble) StartTrayMotion(a, M::None, now);
        }
        bool done = false;
        const float local = static_cast<float>(now - a.exit_started)
                          - static_cast<float>(a.exit_delay);
        switch (a.exit) {
        case X::Fade: {
            const float t = std::clamp(local / kTrayFadeMs, 0.0f, 1.0f);
            a.opacity = a.exit_opacity * (1.0f - t) * (1.0f - t);
            done = t >= 1.0f;
            break;
        }
        case X::Tumble: {
            if (local < 0.0f) break; // staggered: waiting its turn
            const float t = std::clamp(local / kTrayTumbleMs, 0.0f, 1.0f);
            const float e = CubicBezier(0.45f, -0.25f, 0.85f, 0.55f, t);
            a.fly = a.from_fly + (1.25f - a.from_fly) * e;
            a.dx = a.from_dx * (1.0f - e);
            a.dy = a.from_dy + (40.0f - a.from_dy) * e;
            a.angle = a.from_angle + (32.0f - a.from_angle) * e;
            a.shrink = 1.0f - 0.08f * e;
            a.hover = 0.0f;
            const float ot = std::clamp((local - 60.0f) / 500.0f, 0.0f, 1.0f);
            a.opacity = a.exit_opacity * (1.0f - CubicBezier(0.42f, 0.0f, 1.0f, 1.0f, ot));
            done = t >= 1.0f;
            break;
        }
        case X::Return: {
            const bool moving = AdvanceTrayMotion(a, now);
            if (a.motion != M::ThrowOut) ease(a.depth, 3.0f, 0.20f);
            a.hover = 0.0f;
            done = !moving && a.depth >= 2.99f;
            if (local > 1200.0f) done = true;
            break;
        }
        }
        dirty = true;
        ++ghosts;
        if (done || ghosts > 8) it = s.trayCards.erase(it);
        else ++it;
    }
    s.trayExitHints.clear();

    if (!animate) {
        s.trayPuffs.clear();
        s.trayLastTick = 0;
        return false;
    }

    const size_t puffs = s.trayPuffs.size();
    s.trayPuffs.erase(std::remove_if(s.trayPuffs.begin(), s.trayPuffs.end(),
        [now](const AppState::TrayPuff& p) {
            return now > p.start && static_cast<float>(now - p.start) >= kTrayPuffMs;
        }), s.trayPuffs.end());
    if (!s.trayPuffs.empty() || puffs != s.trayPuffs.size()) dirty = true;
    // A new interaction must not inherit a long gap since the last idle paint.
    if (!dirty) s.trayLastTick = 0;
    return dirty;
}

static bool HoverHintIsCommand(ui::HitTestResult::Region region) {
    using R = ui::HitTestResult;
    switch (region) {
    case R::None:
    case R::Row:
    case R::Pane:
    case R::Tab:
    case R::SidebarItem:
    case R::SidebarHeader:
    case R::TrayCard:
    case R::AddressBar:
    case R::ColumnHeader:
    case R::StatusBar:
    case R::StatusBarTask:
        return false;
    default:
        return true;
    }
}

static std::wstring ContextStatusHint(const app::Tab* tab) {
    if (!tab) return {};
    if (IsSettingsTab(tab)) return l10n::Get(l10n::StringId::Settings);
    if (IsRecycleTab(tab)) return l10n::Get(l10n::StringId::StatusHintRecycle);
    std::wstring kind;
    app::ParsePulsePath(tab->current_path, &kind, nullptr);
    if (kind == L"search") return l10n::Get(l10n::StringId::StatusHintSearch);
    if (tab->net_readonly) return l10n::Get(l10n::StringId::StatusHintReadonly);
    if (tab->SelectedCount() > 0) return l10n::Get(l10n::StringId::StatusHintSelected);
    return l10n::Get(l10n::StringId::StatusHintIdle);
}

bool PumpClipboardAvailability(AppState& s, ULONGLONG now) {
    const bool tray_present = s.appPrefs.staging_tray_enabled && !s.tray.batches().empty();
    auto& availability = s.clipboard_availability;
    bool changed = availability.UpdateVersioned(GetClipboardSequenceNumber(),
        IsClipboardFormatAvailable(CF_HDROP) != 0, tray_present, s.tray.AvailabilityRevision(), [&] {
            std::vector<std::wstring> paths;
            if (tray_present) {
                paths.reserve(s.tray.batches().back().items.size());
                for (const auto& item : s.tray.batches().back().items)
                    if (item.exists) paths.push_back(item.path);
            }
            return paths;
        }, ops::ClipboardHasShellFiles());
    changed = availability.Consume() || changed;
    if (auto request = availability.BeginRefresh(now)) {
        const auto mailbox = availability.mailbox();
        const uint64_t generation = request->generation;
        if (!s.worker.EnqueueIo([request = std::move(*request), mailbox] {
            const auto cancelled = [&] { return mailbox->generation.load() != request.generation; };
            auto result = app::ProbeClipboardAvailability(request, ops::ReadClipboard,
                [](const std::wstring& source) {
                    return !path::IsDriveRootPath(source) &&
                        GetFileAttributesW(source.c_str()) != INVALID_FILE_ATTRIBUTES;
                }, cancelled);
            mailbox->Publish(std::move(result));
        })) availability.RetryRefresh(generation);
    }
    return changed;
}

bool CanPasteIntoCurrent(AppState& s, bool refresh) {
    if (refresh && PumpClipboardAvailability(s, GetTickCount64()))
        InvalidateRect(s.hwnd, nullptr, FALSE);
    const auto* tab = ActiveTab(s);
    return tab && !tab->current_path.empty() &&
        (!fs::IsVirtualPath(tab->current_path) || (app::IsDeviceTab(tab) &&
            app::DeviceRegistry::Instance().FolderWritable(tab->current_path))) &&
        !tab->net_readonly && s.clipboard_availability.Available();
}

static void FillStatusVm(AppState& s, ui::WindowViewModel& vm) {
    if (app::Tab* sel_tab = ActiveTab(s); sel_tab && sel_tab->content_results && sel_tab->SelectedCount() > 1) {
        wchar_t count[64]{};
        swprintf_s(count, l10n::Get(l10n::StringId::SelectedCountFormat).c_str(), sel_tab->SelectedCount());
        const std::optional<uint64_t> bytes = ContentSelectionSize(*sel_tab);
        vm.status.selection_text = std::wstring(count) + L"  " +
            (bytes ? pulse::format::ByteSize(*bytes, true) : l10n::Get(l10n::StringId::LoadingEllipsis));
    }
    ops::OpStatus st = s.ops.Status();
    if (st.active || !st.last_error.empty() || !st.summary.empty()) {
        vm.status.task_text = st.last_error.empty() ? st.summary
            : st.summary + L" — " + st.last_error;
        vm.status.task_progress = st.active ? st.percent : -1.0f;
        if(s.contentSelectionAction) vm.status.selection_text=l10n::Get(l10n::StringId::OpPreparingList);
    }
    {
        std::wstring idx = s.index.Status();
        app::Tab* active = ActiveTab(s);
        std::wstring virtual_kind;
        std::wstring virtual_rest;
        const bool search_visible = active &&
            app::ParsePulsePath(active->current_path, &virtual_kind, &virtual_rest) &&
            virtual_kind == L"search";
        if (!idx.empty() && !vm.status.query_active && (s.paletteSearching || search_visible)) {
            if (!vm.status.status_text.empty()) vm.status.status_text += L"  ";
            vm.status.status_text += idx;
        }
    }
    if (s.showFps) {
        wchar_t perf[256];
        swprintf_s(perf, l10n::Get(l10n::StringId::PerformanceFormat).c_str(),
            s.lastFrameMs, s.lastFps, s.timing.enum_ms, s.timing.sort_ms,
            s.processCpuPercent, s.workingSetMb);
        wchar_t breakdown[96];
        swprintf_s(breakdown, L"  D %.1f ms  P %.1f ms",
            s.timing.draw_ms, s.timing.present_ms);
        vm.status.performance_text = std::wstring(perf) + breakdown;
        wchar_t lumaStatsEnabled[8]{};
        const bool showLumaStats = GetEnvironmentVariableW(
            L"PULSE_LUMATEXT_STATS", lumaStatsEnabled, ARRAYSIZE(lumaStatsEnabled)) > 0;
        wchar_t compactPerf[160];
        const auto* lumaStats = showLumaStats ? s.compositor.GetLumaTextStats() : nullptr;
        if (lumaStats && s.compositor.LumaTextEnabled()) {
            swprintf_s(compactPerf,
                L"DEV %.1f ms  D %.1f  P %.1f  %.0f FPS  LT %llu/%llu E%llu  %.0f MB",
                s.lastFrameMs, s.timing.draw_ms, s.timing.present_ms, s.lastFps,
                static_cast<unsigned long long>(lumaStats->surface_cache_hits),
                static_cast<unsigned long long>(lumaStats->surface_cache_misses),
                static_cast<unsigned long long>(lumaStats->surface_cache_evictions),
                s.workingSetMb);
        } else {
            swprintf_s(compactPerf, L"DEV  %.1f ms  D %.1f  P %.1f  %.0f FPS  %.0f MB",
                s.lastFrameMs, s.timing.draw_ms, s.timing.present_ms,
                s.lastFps, s.workingSetMb);
        }
        vm.status.performance_compact_text = compactPerf;
    } else {
        const auto region = static_cast<ui::HitTestResult::Region>(s.hoverRegion);
        if (HoverHintIsCommand(region))
            vm.status.hint_text = TooltipForHover(s);
        if (vm.status.hint_text.empty())
            vm.status.hint_text = ContextStatusHint(ActiveTab(s));
    }
}

static void PublishReadyPaneProjections(AppState& s) {
    const bool any_ready = std::any_of(Panes(s).begin(), Panes(s).end(), [](const auto& pane) {
        const auto* tab = pane->ActiveTab();
        return tab && app::PaneProjectionReady(*tab);
    });
    if (!any_ready) return;
    const auto content = s.renderer.ContentRect(
        static_cast<float>(s.compositor.Width()), static_cast<float>(s.compositor.Height()));
    std::vector<std::pair<app::Pane*, D2D1_RECT_F>> panes;
    if (Root(s)) app::LayoutSplitTree(*Root(s), content, 8.0f * s.scale, panes);
    else panes.emplace_back(s.pane, content);
    const auto submit = ProjectionSubmitter(s);
    for (const auto& [pane, bounds] : panes) {
        auto* tab = pane->ActiveTab();
        if (!tab || !app::PaneProjectionReady(*tab)) continue;
        ui::PaneViewModel before;
        app::FillPaneViewModel(before, *pane, &s.places, submit);
        if (!app::PaneProjectionReady(*tab)) continue;
        app::SyncPaneProjection(*tab, &s.places, submit, true);
        tab->PruneFileGroupSelection();
        ui::PaneViewModel after;
        app::FillPaneViewModel(after, *pane, &s.places, submit);
        if (tab->pending_view_projection) continue;

        const auto reveal = std::exchange(tab->projection_reveal_selection, std::nullopt);
        if (pane == s.pane && reveal && reveal->first == tab->selection_revision &&
            reveal->second == tab->scroll_y && after.ViewIndex(tab->selected_index) >= 0) {
            EnsureRowVisible(s, *tab, tab->selected_index);
            s.scrollTargetY = tab->scroll_y;
            continue;
        }
        const float previous_scroll = tab->scroll_y;
        const float maximum = s.renderer.MaxScrollForPane(after, bounds);
        float target = previous_scroll;
        if (previous_scroll > 0.0f && !before.projection_loading && before.EntryCount()) {
            const auto [first, last] = s.renderer.VisibleRangeInPane(before, bounds);
            const auto viewport = s.renderer.PaneListRect(before, bounds);
            for (int row = first; row <= last; ++row) {
                const auto item = s.renderer.ItemRectInPane(before, bounds, row);
                if (item.bottom <= viewport.top || item.top >= viewport.bottom) continue;
                const int next = after.ViewIndex(before.SourceIndex(row));
                if (next < 0) continue;
                target += s.renderer.ItemRectInPane(after, bounds, next).top - item.top;
                break;
            }
        }
        tab->scroll_y = std::clamp(target, 0.0f, maximum);
        if (pane == s.pane) {
            const float delta = tab->scroll_y - previous_scroll;
            s.scrollTargetY = std::clamp(s.scrollTargetY + delta, 0.0f, maximum);
            if (s.keyboardScroll) s.keyboardScrollFrom.y += delta;
        }
    }
}

void PrepareViewState(AppState& s) {
    s.hitTestVmValid = false;
    if (s.hwnd) {
        const auto* active = s.window_tabs.Active();
        auto title = active ? app::LayoutTabTitle(*active) : std::wstring{};
        title = title.empty() ? L"Pulse" : title + L" - Pulse";
        if (s.windowTitleCache != title) {
            SetWindowTextW(s.hwnd, title.c_str());
            s.windowTitleCache = std::move(title);
        }
    }
    if (!s.pane) return;
    ForEachPane(s, [&](app::Pane& pane) {
        if (auto* tab = pane.ActiveTab()) {
            tab->SetShowHiddenFiles(s.appPrefs.show_hidden_files);
            tab->SetShowProtectedOsFiles(s.appPrefs.show_protected_os_files);
        }
    });
    SyncColumnStrips(s);
    PublishReadyPaneProjections(s);

    const auto* tab = ActiveTab(s);
    std::wstring kind, rest;
    if (tab && app::ParsePulsePath(tab->current_path, &kind, &rest) &&
        kind == L"settings" && app::SettingsController::PageFromName(rest) == 4)
        RequestDuplicateVolumeCache(s);
    if (!s.showDetailsPanel || s.showTerminalPanel || !tab || tab->SelectedCount() != 1) {
        if (!s.detailsSelPath.empty()) {
            s.detailsSelPath.clear();
            ++s.detailsRequestId;
            s.detailsSelValid = false;
            s.detailsMetaPath.clear();
        }
        return;
    }
    if (!tab->snapshot || tab->selected_index < 0 ||
        tab->selected_index >= static_cast<int>(tab->EntryCount())) return;
    const auto& entry = tab->EntryAt(static_cast<size_t>(tab->selected_index));
    const bool penetrated = !entry.link_target.empty();
    const auto path = penetrated ? entry.link_target : EntryFullPath(*tab, tab->selected_index);
    if (path.empty()) return;
    const auto& modified = penetrated ? entry.link_target_mtime : entry.mtime;
    if (s.detailsSelPath == path &&
        (modified.dwHighDateTime != 0 || modified.dwLowDateTime != 0))
        s.detailsModified = modified;
    if (ShouldRequestDetailsMeta(s, *tab, path)) {
        const bool different_path = s.detailsSelPath != path;
        s.detailsSelPath = path;
        ++s.detailsRequestId;
        s.detailsProbeGeneration = tab->applied_generation;
        s.detailsProbeViewGeneration = tab->view_generation;
        s.detailsProbeSnapshot = tab->snapshot;
        s.detailsProbeTick = GetTickCount64();
        if (different_path) {
            s.detailsScroll = 0.0f;
            s.detailsScrollMotion.Reset();
        }
        // Drop old facts before the worker publishes the next request version.
        s.detailsSelValid = false;
        s.detailsTypeName.clear();
        s.detailsMetaPath.clear();
        s.detailsOwner.clear();
        s.detailsPermissions.clear();
        s.detailsDrive.clear();
        s.detailsFileSystem.clear();
        s.detailsFreeSpace.clear();
        if (!fs::IsVirtualPath(path))
            GetDetailsMetaWorker().Submit(s.hwnd, path, s.detailsWindowEpoch, s.detailsRequestId);
    }
    s.detailsStarred = s.places.IsStarred(path);
}

ui::WindowViewModel BuildVm(AppState& s, bool include_status) {
    if (!s.pane) return {};
    profile::VmProfileProbe vm_profile;
    s.changes.visible_paths.clear();
    s.changes.visible_badges.clear();
    s.home_catalog.FillDriveLabels(s.sidebar);
    const auto fold_now = app::PaneAnimationTimeMs();
    const bool animate_sidebar = s.renderer.MotionEnabled() && !s.shot_high_contrast && !ui::IsHighContrast();
    constexpr int starred_id = static_cast<int>(app::SidebarSectionId::Starred);
    const bool starred_disclosure_visible = !(s.sidebarHiddenMask & (1u << starred_id)) &&
        !s.sidebar.starred.empty() && !ui::SidebarRailLayout(
            s.renderer.EffectiveSidebarWidth(static_cast<float>(s.compositor.Width())), s.scale);
    s.sidebarStarredAnimation.Tick(s.starredExpanded, fold_now, animate_sidebar && starred_disclosure_visible,
                                   ui::BinaryTransition::kDisclosureMs);
    const float starred_progress = s.sidebarStarredAnimation.value;
    ui::WindowViewModel vm = app::BuildWindowViewModel(*s.pane, s.sidebar,
        s.pane->focused, s.maximized, s.darkMode, &s.places, s.sidebarCollapsedMask,
        s.sidebarHiddenMask, starred_disclosure_visible && starred_progress > 0.0f, &s.sidebarOrder,
        s.sidebarQuickAccessHiddenMask, include_status, ProjectionSubmitter(s));
    vm_profile.Mark(profile::VmPhase::Base);
    vm.details_motion_sampled = true;
    vm.pane.row_action_mask = app::RowActionMask(s.ctxMenuPrefs.builtin_hidden,
        s.ctxMenuPrefs.BuiltinOrder(app::BuiltinMenuSurface::RowButtons));
    const auto command_context = BuildCommandContext(s);
    vm.toolbar_order.clear();
    for (const int command : s.appPrefs.toolbar_order) {
        if (const auto* program = app::FindToolbarProgram(s.appPrefs.toolbar_programs, command)) {
            vm.toolbar_commands.push_back({command, app::ToolbarProgramLabel(program->path), app::kToolbarProgramGlyph,
                true, ui::fluent::MenuPictogram::None, false, program->path});
        } else if (app::FindCommandDescriptor(command)) {
            const auto item = app::BuildCommandMenuItem(command, command_context);
            vm.toolbar_commands.push_back({command, item.text, item.glyph, item.enabled, item.pictogram, item.checked, {}});
        } else continue;
        vm.toolbar_order.push_back(command);
    }
    s.renderer.SetToolbarOrder(vm.toolbar_order);
    vm.can_paste = command_context.can_paste;
    vm.selection_has_drive_root = command_context.selection_has_drive_root;
    constexpr int toolbar_commands[] = {app::CmdCut, app::CmdCopy, app::CmdPaste,
        app::CmdRename, app::CmdDelete, app::CmdProperties};
    auto& toolbar_enabled = vm.toolbar_commands_enabled.emplace();
    for (size_t i = 0; i < toolbar_enabled.size(); ++i)
        toolbar_enabled[i] = app::IsCommandEnabled(toolbar_commands[i], command_context);
    vm_profile.Mark(profile::VmPhase::Commands);
    vm.operation_center_open = s.operationCenter && s.operationCenter->IsVisible();
    for (const auto& task : CollectOperationCenterTasks(s)) {
        if (task.active || task.phase == ops::OpPhase::Queued) ++vm.operation_count;
        else if (task.phase == ops::OpPhase::Failed) vm.operation_failed = true;
    }
    vm_profile.Mark(profile::VmPhase::Operations);
    for (auto& group : vm.sidebar) {
        if (group.id == static_cast<int>(app::SidebarSectionId::QuickAccess)) {
            s.sidebarProjectAnimation.Apply(group, fold_now, animate_sidebar);
        } else if (group.id == starred_id && !group.items.empty()) {
            group.items.front().expanded = s.starredExpanded;
            group.items.front().disclosure_progress = starred_progress;
            for (auto& item : group.items) {
                if (!item.starred_child) continue;
                item.presence = starred_progress;
                item.exiting = !s.starredExpanded;
            }
        }
        group.expansion = group.collapsed ? 0.0f : 1.0f;
        if (const auto it = s.sidebarFoldTracks.find(group.id); it != s.sidebarFoldTracks.end()) {
            const float t = std::clamp(static_cast<float>(fold_now - it->second.started) / 180.0f, 0.0f, 1.0f);
            const float eased = t * t * (3.0f - 2.0f * t);
            group.expansion = it->second.from + (it->second.to - it->second.from) * eased;
        }
    }
    vm_profile.Mark(profile::VmPhase::Sidebar);
    app::FillWindowTabStrip(vm, s.window_tabs);
    vm_profile.Mark(profile::VmPhase::Tabs);
    vm.show_pinned_tab_names = s.appPrefs.show_pinned_tab_names;
    vm.settings_list_smart_date = s.appPrefs.list_smart_date;
    vm.settings_list_zebra_rows = s.appPrefs.list_zebra_rows;
    vm.settings_list_size_bar = s.appPrefs.list_size_bar;
    vm.settings_auto_folder_size = s.appPrefs.auto_folder_size;
    vm.settings_folder_sort = s.appPrefs.folder_sort_mode;
    vm.sidebar_scroll = s.sidebarScroll;
    vm.staging_tray_enabled = s.appPrefs.staging_tray_enabled;
    s.stagingTrayAnimation.Tick(vm.staging_tray_enabled, fold_now,
        s.renderer.MotionEnabled() && !s.shot_high_contrast && !ui::IsHighContrast(), 180.0f);
    vm.staging_tray_presence = s.stagingTrayAnimation.value;
    vm.sidebar_scrollbar_opacity = s.sidebarScrollbarFade.opacity;
    vm.sidebar_scrollbar_expand = s.sidebarScrollbarFade.expand;
    if (s.groupDragActive) {
        vm.sidebar_group_drag_id = s.groupDragId;
        if (s.groupGapVisible) vm.sidebar_group_gap_line_y = s.groupGapLineY;
    }
    if (s.pinDragActive) {
        vm.sidebar_pin_drag_index = s.pinDragRun;
        if (s.pinGapVisible) vm.sidebar_pin_gap_line_y = s.pinGapLineY;
    }
    vm_profile.Mark(profile::VmPhase::Other);
    if (include_status) FillStatusVm(s, vm);
    vm_profile.Mark(profile::VmPhase::Status);
    // 1B-2 overlays: cut rows, drag feedback, breadcrumb hover.
    if (!s.cutPaths.empty()) {
        app::Tab* tab = ActiveTab(s);
        if (tab && !tab->current_path.empty()) {
            for (const auto& cutPath : s.cutPaths) {
                if (fs::ParentPath(cutPath) != tab->current_path) continue;
                const size_t slash = cutPath.find_last_of(L"\\/");
                vm.pane.cut_names.insert(slash == std::wstring::npos
                    ? cutPath : cutPath.substr(slash + 1));
            }
        }
    }
    vm.pane.drop_target_index = s.dropRow;
    vm.pane.rename_index = s.renameIndex;
    vm.address_editing = s.addressEditing;
    vm.address_searching = s.addressSearching;
    vm.address_search_current = s.addressSearchCurrent;
    vm.address_search_has_text = s.addressSearching && s.hwndAddressEdit &&
                                GetWindowTextLengthW(s.hwndAddressEdit) > 0;
    vm.address_search_animation = s.addressSearchAnimation;
    vm.address_path_animation = s.addressPathAnimation;
    vm.address_path_closing_text = s.addressPathClosingText;
    vm.address_scope_animation = s.addressScopeAnimation;
    FillAddressSearchView(s, vm);
    if (vm.address_searching && !s.addressSearching) vm.address_search_animation = 1.0f;
    vm.splitter_pressed = s.splitterDragging;
    vm.details_resize_pressed = s.detailsPanelResizing;
    const auto* marquee_tab = s.marqueeActive ? ActiveTab(s) : nullptr;
    if (marquee_tab && marquee_tab->network_identity == s.marqueeTabIdentity &&
        marquee_tab->view_generation == s.marqueeViewGeneration) {
        vm.pane.marquee_active = true;
        vm.pane.marquee_rect = D2D1::RectF(
            static_cast<float>(std::min(s.marqueeStart.x, s.marqueeCur.x)),
            static_cast<float>(std::min(s.marqueeStart.y, s.marqueeCur.y)),
            static_cast<float>(std::max(s.marqueeStart.x, s.marqueeCur.x)),
            static_cast<float>(std::max(s.marqueeStart.y, s.marqueeCur.y)));
    }
    vm.breadcrumb_hover = s.breadcrumbHover;
    vm.breadcrumb_drop = s.dropBreadcrumb;
    vm.sidebar_drop_index = s.dropSidebar;
    // Sidebar tag reorder: emit the tags group in the tentative drag order and
    // feed each tag its current slide offset (slot units).
    int tagsGroup = -1;
    for (int g = 0; g < static_cast<int>(vm.sidebar.size()); ++g) {
        if (!vm.sidebar[g].items.empty() && vm.sidebar[g].items[0].is_tag) { tagsGroup = g; break; }
    }
    if (tagsGroup >= 0) {
        auto& items = vm.sidebar[tagsGroup].items;
        if (!s.tagRenameId.empty()) {
            const std::wstring editing_path = app::MakeTagPath(s.tagRenameId);
            for (auto& item : items) item.editing = item.path == editing_path;
        }
        if (s.tagDragActive && s.tagOrder.size() == items.size()) {
            std::vector<ui::SidebarItem> reordered;
            reordered.reserve(items.size());
            for (int idx : s.tagOrder) reordered.push_back(std::move(items[idx]));
            items = std::move(reordered);
            for (int pos = 0; pos < static_cast<int>(s.tagOrder.size()); ++pos) {
                if (s.tagOrder[pos] == s.tagDragTag) { vm.tag_drag_item = pos; break; }
            }
            vm.tag_drag_group = tagsGroup;
            vm.tag_drag_y = s.tagDragY;
            vm.tag_gap_line_y = s.tagGapVisible ? s.tagGapLineY : 0.0f;
        }
        for (auto& it : items) {
            const auto off = s.tagOffsets.find(it.label);
            if (off != s.tagOffsets.end()) it.y_offset = off->second;
        }
    }
    vm_profile.Mark(profile::VmPhase::Other);
    // Title-bar tabs: emit the tentative drag order and slide offsets.
    if (s.pane && !vm.tabs.empty()) {
        const bool dragging = s.tabDragging && s.tabOrder.size() == vm.tabs.size();
        if (dragging) {
            std::vector<ui::TabView> reordered;
            reordered.reserve(vm.tabs.size());
            for (int idx : s.tabOrder) {
                if (idx >= 0 && idx < static_cast<int>(vm.tabs.size()))
                    reordered.push_back(std::move(vm.tabs[static_cast<size_t>(idx)]));
            }
            if (reordered.size() == vm.tabs.size()) vm.tabs = std::move(reordered);
            for (int pos = 0; pos < static_cast<int>(s.tabOrder.size()); ++pos) {
                if (s.tabOrder[pos] == s.tabDragIndex) { vm.tab_drag_index = pos; break; }
            }
            vm.tab_drag_x = s.tabDragFloatLeft;
            vm.tab_drag_count = s.tabDragRunLen;
            vm.tab_drag_chip = s.tabDragFromChip;
            if (s.tabDragRunLen > 1) vm.tab_drag_index = s.tabDragRunPos;
            const int origActive = static_cast<int>(s.window_tabs.active);
            for (int pos = 0; pos < static_cast<int>(s.tabOrder.size()); ++pos) {
                const bool isActive = s.tabOrder[pos] == origActive;
                vm.tabs[static_cast<size_t>(pos)].active = isActive;
                if (isActive) vm.active_tab = pos;
            }
        }
        for (int pos = 0; pos < static_cast<int>(vm.tabs.size()); ++pos) {
            const int orig = dragging ? s.tabOrder[pos] : pos;
            if (orig < 0 || orig >= static_cast<int>(s.window_tabs.items.size())) continue;
            const app::LayoutTab* key = s.window_tabs.items[static_cast<size_t>(orig)].get();
            const auto off = s.tabOffsets.find(key);
            if (off != s.tabOffsets.end())
                vm.tabs[static_cast<size_t>(pos)].x_offset = off->second;
        }
        for (size_t gi = 0; gi < vm.tab_groups.size(); ++gi) {
            const auto off = s.chipOffsets.find(vm.tab_groups[gi].id);
            if (off != s.chipOffsets.end()) vm.tab_groups[gi].x_offset = off->second;
        }
    }
    vm_profile.Mark(profile::VmPhase::Tabs);
    // Staging tray card stack: live window (top first) + exiting ghosts.
    {
        const auto entries = TrayDeckEntries(s.tray, static_cast<size_t>(TrayStackTop(s)),
                                             static_cast<size_t>(TrayDeckCap(s)));
        ui::TrayDeckView& deck = vm.tray_deck;
        deck.open = s.trayOpen;
        deck.spread = s.traySpread;
        deck.offset = TrayStackTop(s);
        deck.total_count = TrayItemTotalCount(s.tray);
        deck.batch_count = static_cast<int>(s.tray.batches().size());
        uint64_t total_size = 0;
        for (const auto& b : s.tray.batches()) total_size += b.total_size;
        deck.total_size = total_size;
        deck.live_count = static_cast<int>(entries.size());
        const int hover_index = TrayDeckHoverIndex(s);
        deck.hovered = hover_index >= 0 && hover_index < deck.live_count ? hover_index : -1;
        auto fill = [&s](ui::TrayCardView& card, const AppState::TrayCardAnim& anim) {
            card.name = anim.name;
            card.folder = anim.folder;
            card.depth = anim.depth;
            card.hover = anim.hover;
            card.appear = anim.appear;
            card.fly = anim.fly;
            card.dx = anim.dx;
            card.dy = anim.dy;
            card.angle = anim.angle;
            card.shrink = anim.shrink;
            card.opacity = anim.opacity;
            card.on_top = anim.motion == AppState::TrayMotion::ThrowOut ||
                          (anim.ghost && anim.exit == AppState::TrayExit::Tumble) ||
                          (s.trayDrag.active && !anim.ghost);
        };
        for (int i = 0; i < deck.live_count; ++i) {
            const TrayDeckEntry& entry = entries[static_cast<size_t>(i)];
            const app::TrayItem& item = *entry.item;
            ui::TrayCardView card;
            card.path = item.path;
            card.batch = entry.batch;
            card.sub = entry.sub;
            card.size = item.size;
            card.is_dir = item.is_dir;
            card.attrs = item.attrs;
            card.missing = !item.exists;
            card.metadata_pending = item.metadata_state == app::TrayMetadataState::Pending ||
                item.metadata_state == app::TrayMetadataState::Resolving;
            card.metadata_unavailable = item.metadata_state == app::TrayMetadataState::Unavailable;
            card.cut = entry.batch >= 0 &&
                entry.batch < static_cast<int>(s.tray.batches().size()) &&
                s.tray.batches()[static_cast<size_t>(entry.batch)].move_intent;
            const auto found = s.trayCards.find(item.path);
            if (found != s.trayCards.end() && !found->second.ghost) {
                fill(card, found->second);
                card.on_top = card.on_top && (i == 0 ||
                    found->second.motion == AppState::TrayMotion::ThrowOut);
            } else {
                card.name = TrayItemName(item.path);
                card.depth = static_cast<float>(i);
            }
            deck.cards.push_back(std::move(card));
        }
        for (const auto& [key, anim] : s.trayCards) {
            if (!anim.ghost) continue;
            ui::TrayCardView card;
            card.path = key;
            card.is_dir = anim.is_dir;
            card.attrs = anim.attrs;
            card.missing = anim.missing;
            card.metadata_pending = anim.metadata_pending;
            card.metadata_unavailable = anim.metadata_unavailable;
            card.cut = anim.cut;
            card.size = anim.size;
            card.ghost = true;
            fill(card, anim);
            deck.cards.push_back(std::move(card));
        }
        const double now = TrayAnimationNow();
        for (const auto& p : s.trayPuffs) {
            if (now < p.start) continue;
            ui::TrayPuffView view;
            view.t = std::clamp(static_cast<float>(now - p.start) / 620.0f, 0.0f, 1.0f);
            view.angle = p.angle;
            view.dist = p.dist;
            view.size = p.size;
            deck.puffs.push_back(view);
        }
    }
    // The tray (including exiting cards) determines the sidebar viewport.
    // Clamp only after it is populated, using the same model as draw/hit-test.
    vm.sidebar_scroll = std::clamp(s.sidebarScroll, 0.0f, s.renderer.SidebarMaxScroll(
        vm, static_cast<float>(s.compositor.Width()),
        static_cast<float>(s.compositor.Height())));
    vm_profile.Mark(profile::VmPhase::Tray);
    // Right details panel: selection info + size walk + tag chips.
    vm.terminal = s.showTerminalPanel ? ActiveEmbeddedTerminal(s) : nullptr;
    vm.terminal_focused = s.terminalFocused;
    vm.terminal_close_pressed = s.terminalClosePressed;
    vm.details_visible = s.showDetailsPanel && !vm.terminal;
    if (vm.details_visible) {
        ui::DetailsPanelView& dv = vm.details;
        dv.scroll_y = s.detailsScroll;
        dv.preview_only = s.detailsPreviewOnly;
        dv.preview_enabled = s.detailsPreviewEnabled;
        dv.preview_expansion = s.detailsPreviewExpansion;
        dv.collapsed_mask = s.detailsCollapsedMask;
        app::Tab* tab = ActiveTab(s);
        const int selCount = tab ? tab->SelectedCount() : 0;
        if (tab && selCount >= 1) {
            dv.has_selection = true;
            dv.multi_count = selCount;
        }
        if (dv.has_selection && selCount == 1 && tab->snapshot &&
            tab->selected_index >= 0 &&
            tab->selected_index < static_cast<int>(tab->EntryCount())) {
            const fs::DirEntry& e = tab->EntryAt(static_cast<size_t>(tab->selected_index));
            const bool penetrated = !e.link_target.empty();
            dv.name = e.name;
            dv.is_dir = penetrated ? e.link_target_is_dir : e.is_dir;
            dv.attrs = e.attrs;
            if (penetrated && e.link_target_is_dir) dv.attrs |= FILE_ATTRIBUTE_DIRECTORY;
            dv.size_value = penetrated ? e.link_target_size : e.size;
            const FILETIME& shown_mtime = penetrated ? e.link_target_mtime : e.mtime;
            dv.modified_value = (static_cast<uint64_t>(shown_mtime.dwHighDateTime) << 32) |
                                shown_mtime.dwLowDateTime;
            dv.view_generation = tab->view_generation;
            dv.path = penetrated ? e.link_target
                                 : EntryFullPath(*tab, tab->selected_index);
        }
        if (dv.has_selection && selCount > 1 && tab->snapshot) {
            uint64_t knownSize = 0;
            int files = 0, folders = 0;
            std::optional<uint64_t> contentSize;
            if(tab->content_results) {
                files=selCount;contentSize=ContentSelectionSize(*tab);knownSize=contentSize.value_or(0);
            } else {
                tab->SelectionSizeSummary(&knownSize, &files, &folders);
            }
            wchar_t composition[96]{};
            if (files && folders)
                swprintf_s(composition,
                    l10n::Get(l10n::StringId::FilesFoldersFormat).c_str(), files, folders);
            else if (files)
                swprintf_s(composition,
                    l10n::Get(l10n::StringId::FilesOnlyFormat).c_str(), files);
            else
                swprintf_s(composition,
                    l10n::Get(l10n::StringId::FoldersOnlyFormat).c_str(), folders);
            dv.type_text = composition;
            dv.size_text = tab->content_results && !contentSize ? l10n::Get(l10n::StringId::LoadingEllipsis) : pulse::format::ByteSize(knownSize, true);
            dv.location_text = fs::IsVirtualPath(tab->current_path)
                ? l10n::Get(l10n::StringId::MultipleLocations)
                : TrayDisplayPath(tab->current_path);
        }
        if (dv.has_selection && dv.multi_count == 1 && !dv.path.empty()) {
            dv.cloud_online = !dv.is_dir && fs::IsCloudPlaceholder(dv.attrs);
            dv.cloud_download_percent = s.cloud_downloads.Percent(dv.path);
            dv.starred = s.places.IsStarred(dv.path);
            if (s.detailsSelValid) {
                dv.created_text = pulse::format::LocalFileTime(s.detailsCreated);
                dv.modified_text = pulse::format::LocalFileTime(s.detailsModified);
                dv.accessed_text = pulse::format::LocalFileTime(s.detailsAccessed);
            }
            dv.location_text = TrayDisplayPath(fs::ParentPath(dv.path));
            dv.attributes_text = DetailsAttributeText(dv.attrs);
            dv.type_text = s.detailsTypeName;
            if (!dv.is_dir) {
                dv.subtitle_text = s.detailsTypeName;
                if (!dv.subtitle_text.empty()) dv.subtitle_text += L"  ";
                dv.subtitle_text += pulse::format::ByteSize(dv.size_value, true);
                dv.size_text = l10n::Format(l10n::StringId::DetailsExactSizeFormat, pulse::format::ByteSize(dv.size_value, true).c_str(),
                               pulse::format::GroupedInt(dv.size_value).c_str());
            }
            if (s.detailsMetaPath == dv.path) {
                dv.owner_text = s.detailsOwner;
                dv.permissions_text = s.detailsPermissions;
                dv.drive_text = s.detailsDrive;
                dv.fs_text = s.detailsFileSystem;
                dv.free_space_text = s.detailsFreeSpace;
            }
            s.renderer.CachedPreviewProperties(dv.path, dv.modified_value, dv.size_value,
                                               dv.preview_properties);
            dv.preset_tags.clear();
            for (int idx = 0; idx < static_cast<int>(s.places.tags.size()); ++idx) {
                ui::DetailsPanelView::TagChip chip;
                chip.name = s.places.tags[static_cast<size_t>(idx)].name;
                chip.color = ui::HexColor(s.places.tags[static_cast<size_t>(idx)].rgb);
                chip.tag_index = idx;
                chip.assigned = s.places.PathHasTag(dv.path, idx);
                dv.preset_tags.push_back(std::move(chip));
            }

        }
    }
    vm.tray_drop = s.dropTray;
    vm_profile.Mark(profile::VmPhase::Details);
    vm.drag_badge = s.dropBadge;
    vm.drag_badge_x = s.dropBadgeX;
    vm.drag_badge_y = s.dropBadgeY;
    vm.hover_region = s.hoverRegion;
    vm.hover_control_index = s.hoverControlIndex;
    vm.hover_sub_index = s.hoverSubIndex;
    vm.hover_pane_index = s.hoverPaneIndex;
    vm.column_resize_pressed = s.columnResizing;
    vm.tooltip_text = s.tooltipText;
    vm.tooltip_x = static_cast<float>(s.hoverPoint.x);
    vm.tooltip_y = static_cast<float>(s.hoverPoint.y);
    vm_profile.Mark(profile::VmPhase::Other);
    FillPaneSlots(s, vm);
    s.home_catalog.Fill(vm.pane, &s.places);
    vm.pane.network_discovery_disabled = NetworkDiscoveryDisabled(s);
    for (auto& slot : vm.pane_slots) {
        s.home_catalog.Fill(slot.pane, &s.places);
        slot.pane.network_discovery_disabled = vm.pane.network_discovery_disabled;
        if (slot.pane.is_home || slot.pane.file_group_positions) {
            const float maximum = s.renderer.MaxScrollForPane(slot.pane, slot.rect);
            slot.pane.scroll_y = std::clamp(slot.pane.scroll_y, 0.0f, maximum);
            const auto index = static_cast<int>(&slot - vm.pane_slots.data());
            if (auto* pane = PaneAtSlot(s, index)) {
                if (auto* tab = pane->ActiveTab()) tab->scroll_y = slot.pane.scroll_y;
            }
            if (slot.focused) {
                vm.pane.scroll_y = slot.pane.scroll_y;
                if (slot.pane.file_group_positions) s.scrollTargetY = std::min(s.scrollTargetY, maximum);
            }
        }
    }
    if (vm.pane.is_home) {
        vm.status.status_text = l10n::Get(vm.pane.home_loading ? l10n::StringId::HomeLoading : l10n::StringId::Home);
        vm.status.selection_text.clear();
    }
    vm_profile.Mark(profile::VmPhase::Panes);
    FillChangePopover(s, vm);
    FillFolderSizes(s, vm);
    vm.window_effect = ui::WindowEffectFromId(s.appPrefs.window_effect);
    vm.background_image = s.appPrefs.background_image;
    vm.wallpaper_visibility = s.appPrefs.wallpaper_visibility;
    vm.settings_accent_hex = s.appPrefs.accent_rgb;
    if (vm.settings_accent_hex.empty()) {
        const auto color = s.accentColor;
        const auto channel = [](float value) { return static_cast<unsigned>(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f); };
        wchar_t hex[8]{};
        swprintf_s(hex, L"%02X%02X%02X", channel(color.r), channel(color.g), channel(color.b));
        vm.settings_accent_hex = hex;
    }
    vm.settings_accent_system = s.appPrefs.accent_follow_system;
    vm.wallpaper_blur = s.appPrefs.wallpaper_blur;
    vm.safe_mode = s.safeMode;
    const auto* settings_tab = ActiveTab(s);
    const auto& input = s.settings_input;
    if (IsSettingsTab(settings_tab) && input.tab == settings_tab->network_identity && input.page == s.settings.page()) {
        if (input.keyboard && GetFocus() == s.hwnd) {
            vm.settings_focus_region = input.focus.region;
            vm.settings_focus_index = input.focus.index;
            vm.settings_focus_sub_index = input.focus.sub_index;
            vm.settings_focus_key = input.focus.path;
        }
        vm.settings_pressed_region = input.pressed.region;
        vm.settings_pressed_index = input.pressed.index;
        vm.settings_pressed_sub_index = input.pressed.sub_index;
        vm.settings_pressed_bounds = input.pressed.control_bounds;
    }
    vm.archive_view = ActiveTab(s) && IsArchiveView(ActiveTab(s)->current_path);
    const auto* group_tab = ActiveTab(s);
    vm.can_group = group_tab && !group_tab->current_path.empty() &&
        !fs::IsVirtualPath(group_tab->current_path) && !vm.archive_view;
    vm.can_empty_recycle = vm.pane.is_recycle && !vm.pane.loading &&
        (!s.recycle_info.valid || s.recycle_info.items > 0);
    return vm;
}

const ui::WindowViewModel& HitTestVm(AppState& s) {
    const int width = s.compositor.Width();
    const int height = s.compositor.Height();
    if (!s.hitTestVmValid || s.hitTestVmWidth != width || s.hitTestVmHeight != height) {
        s.hitTestVm = BuildVm(s, false);
        s.hitTestVmWidth = width;
        s.hitTestVmHeight = height;
        s.hitTestVmValid = true;
    }
    return s.hitTestVm;
}

// True while the sidebar is collapsed to its icon rail: rows carry no text, so
// every hover needs a name hint. EffectiveSidebarWidth returns pixels (the
// upstream DIP-scaling fix), which is what the rail test expects.
bool SidebarRailActive(const AppState& s) {
    return ui::SidebarRailLayout(
        s.renderer.EffectiveSidebarWidth(static_cast<float>(s.compositor.Width())), s.scale);
}

void ApplyHoverTarget(AppState& s, const ui::HitTestResult& hit) {
    s.hoverRegion = static_cast<int>(hit.region);
    s.hoverControlIndex = hit.index;
    s.hoverSubIndex = hit.sub_index;
    s.hoverPath = hit.path;
    s.hoverLabel = hit.label;
    s.hoverSince = GetTickCount64();
    s.tooltipText.clear();
}

std::wstring TooltipForHover(AppState& s) {
    using R = ui::HitTestResult;
    using I = l10n::StringId;
    auto text = [](I id) -> const std::wstring& { return l10n::Get(id); };
    switch (static_cast<R::Region>(s.hoverRegion)) {
    case R::AddressSearch: return text(I::Search);
    case R::AddressSearchScope: {
        const auto* tab = ActiveTab(s);
        const bool current = !s.addressSearching && IsAddressSearchResults(tab)
            ? tab->search_input_current : s.addressSearchCurrent;
        return text(current ? I::LocationCurrent : I::LocationIndexed);
    }
    case R::AddressSearchMode: return text(I::SearchModeName);
    case R::AddressSearchContent: return text(I::SearchModeContent);
    case R::AddressSearchOptions: return text(I::SearchOptions);
    case R::ContentIndexManage:
    case R::SettingsContentIndex: return text(I::ContentIndexManage);
    case R::AddressSearchClear: return text(I::Clear);
    case R::AddressSearchClose: return text(I::Back);
    case R::TabClose: return text(I::TooltipCloseTab);
    case R::Tab: {
        if (!s.pane) return L"";
        int i = s.hoverControlIndex;
        if (s.tabDragging && i >= 0 && i < static_cast<int>(s.tabOrder.size()))
            i = s.tabOrder[static_cast<size_t>(i)];
        if (i < 0 || i >= static_cast<int>(s.window_tabs.items.size()) ||
            !s.window_tabs.items[static_cast<size_t>(i)])
            return L"";
        const auto& layout_tab = *s.window_tabs.items[static_cast<size_t>(i)];
        std::wstring label = app::LayoutTabTitle(layout_tab);
        const auto* folder = layout_tab.ActiveFolder();
        if (folder && !folder->current_path.empty())
            label += L" — " + pulse::path::StripExtendedPathPrefix(folder->current_path);
        return label;
    }
    case R::TabNew: return text(I::TooltipNewTab);
    case R::ThemeToggle: return text(I::TooltipToggleTheme);
    case R::SettingsButton: return text(I::Settings);
    case R::HomeButton: return text(I::Home);
    case R::HomeCard: return s.hoverLabel + L"  " + s.hoverPath;
    case R::HomeCustomize: return l10n::Pick(L"自定义快捷访问", L"Customize quick access");
    case R::SettingsFind: return text(I::SettingsFind);
    case R::SettingsNav: {
        if (s.hoverControlIndex == 10) return l10n::Pick(L"快捷键", L"Shortcuts");
        if (s.hoverControlIndex == 11) return l10n::Pick(L"快捷访问", L"Quick access");
        const I names[]={I::SettingsGeneral,I::SettingsSearchIndex,I::SettingsContextMenu,I::SettingsAboutDiagnostics,I::SettingsDuplicates};
        return s.hoverControlIndex>=0 && s.hoverControlIndex<static_cast<int>(std::size(names)) ? text(names[s.hoverControlIndex]) : L"";
    }
    case R::SettingsShortcut:
        if (s.hoverControlIndex == ui::ShortcutRemove) return l10n::Pick(L"移除快捷键", L"Remove shortcut");
        if (s.hoverControlIndex == ui::ShortcutReset) return l10n::Pick(L"恢复默认快捷键", L"Reset shortcut");
        return {};
    case R::SettingsHomeQuickAccess:
        if (s.hoverControlIndex == ui::HomeAccessRemove) return l10n::Pick(L"移除文件夹", L"Remove folder");
        if (s.hoverControlIndex == ui::HomeAccessMoveUp) return l10n::Get(l10n::StringId::MoveUp);
        if (s.hoverControlIndex == ui::HomeAccessMoveDown) return l10n::Get(l10n::StringId::MoveDown);
        return {};
    case R::SettingsEffect: {
        if (s.hoverControlIndex >= 0 && s.hoverControlIndex < ui::kWindowEffectCount) {
            static constexpr I effects[] = {
                I::EffectNone, I::EffectAcrylic, I::EffectMica, I::EffectMicaAlt,
            };
            wchar_t label[128]{};
            swprintf_s(label, text(I::WindowEffectFormat).c_str(),
                       text(effects[s.hoverControlIndex]).c_str());
            return label;
        }
        return text(I::SettingsWindowEffect);
    }
    case R::SettingsWallpaper:
        if (s.hoverControlIndex == 2) return text(I::MatchWindowSizeHint);
        return text(s.hoverControlIndex == 1
            ? I::TooltipClearBackground : I::TooltipChooseBackground);
    case R::SettingsDensity: return text(I::SettingsRowHeight);
    case R::SettingsFolderSort: return text(I::SettingsFolderSort);
    case R::SettingsWallpaperLook: return text(I::SettingsWallpaperLook);
    case R::SettingsWallpaperBlur: return text(I::SettingsWallpaperBlur);
    case R::SettingsAccent:
        return text(s.hoverControlIndex == 0 ? I::CustomColor : I::TooltipFollowAccent);
    case R::SettingsToggle:
        if (s.hoverControlIndex == 4) return text(I::SettingsShowPerformance);
        return L"";
    case R::SettingsIndexExcludeAction: return text(I::TooltipAddExclusion);
    case R::SettingsIndexExcludeRemove: return text(I::TooltipRemoveExclusion);
    case R::SettingsDiagnosticsAction: {
        if (s.hoverControlIndex >= 3 && s.hoverControlIndex <= 5) {
            const I transfer[] = {I::ExportSettingsTitle, I::ImportSettingsTitle,
                I::RestartNow};
            return text(transfer[s.hoverControlIndex - 3]);
        }
        static constexpr I actions[] = {
            I::OpenDiagnostics, I::ClearDiagnostics, I::ExportDiagnostics,
        };
        return s.hoverControlIndex >= 0 && s.hoverControlIndex < 3
            ? text(actions[s.hoverControlIndex]) : L"";
    }
    case R::Minimize: return text(I::Minimize);
    case R::Maximize: return text(s.maximized ? I::Restore : I::Maximize);
    case R::Close: return text(I::Close);
    case R::NavBack: return text(I::Back);
    case R::NavForward: return text(I::Forward);
    case R::NavUp: return text(I::Up);
    case R::NavRefresh: return text(I::Refresh);
    case R::BreadcrumbSegment: return s.hoverLabel;
    case R::CustomToolbarCommand: {
        if (const auto* program = app::FindToolbarProgram(s.appPrefs.toolbar_programs, s.hoverControlIndex))
            return app::ToolbarProgramLabel(program->path);
        const auto* descriptor = app::FindCommandDescriptor(s.hoverControlIndex);
        if (!descriptor) return L"";
        auto label = l10n::Get(descriptor->label);
        const auto keys = app::CommandShortcutText(app::EffectiveCommandShortcut(descriptor->command));
        if (!keys.empty()) label += L"  " + keys;
        return label;
    }
    case R::NewButton: return text(I::New);
    case R::Cut: {
        const auto keys = app::CommandShortcutText(app::EffectiveCommandShortcut(app::CmdCut));
        return text(I::Cut) + (keys.empty() ? L"" : L"  " + keys);
    }
    case R::Copy: {
        const auto keys = app::CommandShortcutText(app::EffectiveCommandShortcut(app::CmdCopy));
        return text(I::Copy) + (keys.empty() ? L"" : L"  " + keys);
    }
    case R::Paste: {
        const auto keys = app::CommandShortcutText(app::EffectiveCommandShortcut(app::CmdPaste));
        return text(I::Paste) + (keys.empty() ? L"" : L"  " + keys);
    }
    case R::Rename: {
        const auto keys = app::CommandShortcutText(app::EffectiveCommandShortcut(app::CmdRename));
        return text(I::Rename) + (keys.empty() ? L"" : L"  " + keys);
    }
    case R::Delete: {
        const auto keys = app::CommandShortcutText(app::EffectiveCommandShortcut(app::CmdDelete));
        return text(I::Delete) + (keys.empty() ? L"" : L"  " + keys);
    }
    case R::EmptyRecycle: return text(I::EmptyRecycleBin);
    case R::Properties: return text(I::Properties);
    case R::SplitButton: return text(I::SplitLayout);
    case R::DetailsToggle: return text(s.showDetailsPanel && !s.showTerminalPanel ? I::CollapseDetails : I::ExpandDetails);
    case R::TerminalClose: return text(I::TerminalEnd);
    case R::PaneMediumIcons: return text(I::MediumIcons);
    case R::PaneDetails: return text(I::ViewDetails);
    case R::ToolbarSort: return text(I::SortBy);
    case R::ToolbarGroup: return text(I::GroupBy);
    case R::ToolbarMore: return s.hoverLabel.empty() ? text(I::More) : s.hoverLabel;
    case R::OperationCenter: return text(I::OperationCenter);
    case R::PaneColumnLayout: return text(I::ColumnLayout);
    case R::PaneViewButton: return text(I::View);
    case R::FilterBox: return text(I::FilterCurrent);
    case R::FilterClear: return text(I::Clear);
    case R::Splitter: return text(I::ResizeSplit);
    case R::DetailsOpen: return text(I::Open);
    case R::DetailsStar: return text(I::Favorite);
    case R::DetailsMore: return text(I::MoreActions);
    case R::DetailsRename: return text(I::Rename);
    case R::DetailsTagAdd: return text(I::AddTag);
    case R::DetailsResize: return text(I::ResizeDetails);
    case R::DetailsPreviewToggle: return text(s.detailsPreviewOnly ? I::PreviewExpandDetails : I::PreviewCollapseDetails);
    // Names the action, matching the star and rename hints beside it.
    case R::DetailsPreviewEnable:
        return text(s.detailsPreviewEnabled ? I::PreviewHide : I::PreviewShow);
    case R::DetailsPreview: return L"";
    case R::StatusBarTask: return text(I::OpDetails);
    case R::StatusBarCancelSearch: return text(I::ContentCancelSearch);
    case R::DetailsNewTab: return text(I::OpenNewTab);
    case R::DetailsCopyPath: return text(I::CopyPath);
    case R::DetailsSection: return text(I::ExpandCollapse);
    case R::DetailsAttrToggle:
        switch (s.hoverControlIndex) {
        case 0: return text(I::ReadOnly);
        case 1: return text(I::Hidden);
        case 2: return text(I::SystemAttributes);
        default: return L"";
        }
    case R::DetailsSecurityChange: return text(I::SystemAttributes);
    case R::RowStar: return text(I::Star);
    case R::RowNewTab: return text(I::OpenNewTab);
    case R::RowMore: return text(I::MoreActions);
    // On the icon rail there is no text to read, so every row (and every folded
    // section's icon) names itself on hover.
    case R::SidebarHeader: return SidebarRailActive(s) ? s.hoverLabel : L"";
    case R::SidebarItem: {
        if (SidebarRailActive(s) && !s.hoverLabel.empty()) return s.hoverLabel;
        if (const app::StarredItem* starred = s.places.FindStarred(s.hoverPath);
            starred && !starred->badge.empty()) {
            return starred->badge;
        }
        if (const auto* badge = s.places.FindQuickAccessBadge(s.hoverPath)) return badge->badge;
        return L"";
    }
    case R::Row: {
        app::Pane* pane = PaneAtSlot(s, s.hoverPaneIndex);
        app::Tab* tab = pane ? pane->ActiveTab() : ActiveTab(s);
        if (tab && tab->snapshot && s.hoverControlIndex >= 0 &&
            s.hoverControlIndex < static_cast<int>(tab->EntryCount())) {
            const auto& entry = tab->EntryAt(s.hoverControlIndex);
            std::wstring tooltip = pulse::format::DriveDisplayName(entry);
            if (!entry.change_type_text.empty()) {
                tooltip += L"  " + entry.change_type_text + L"  " + entry.full_path;
                if (!entry.change_old_path.empty() && entry.change_old_path != entry.full_path)
                    tooltip += L" (" + entry.change_old_path + L" → " + entry.full_path + L")";
                return tooltip;
            }
            std::wstring full = entry.full_path;
            if (full.empty() && !fs::IsVirtualPath(tab->current_path)) {
                full = tab->current_path;
                if (!full.empty() && !full.ends_with(L"\\")) full += L"\\";
                full += entry.name;
            }
            if (entry.is_dir && !entry.change_record_only)
                tooltip = pulse::path::KnownFolderDisplayName(full, tooltip);
            const std::wstring name_only = tooltip;
            if (app::IsUnderCloudFilesRoot(full)) {
                const uint64_t modified = (static_cast<uint64_t>(entry.mtime.dwHighDateTime) << 32) | entry.mtime.dwLowDateTime;
                tooltip += L"  " + l10n::Get(ui::CloudStatusLabel(entry.attrs,
                    fs::CloudSyncProbe::Instance().Lookup(full, modified)));
            }
            // Narrow panes drop columns; keep their facts reachable on hover.
            if (tab->EffectiveViewMode() == ui::ViewMode::Details) {
                using K = ui::MainRenderer::ColumnKind;
                const uint32_t shown = s.renderer.PaintedColumnMask(std::max(0, s.hoverPaneIndex));
                auto hidden = [&](K kind) { return shown && !(shown & (1u << static_cast<uint32_t>(kind))); };
                std::wstring view_kind;
                app::ParsePulsePath(tab->current_path, &view_kind, nullptr);
                const bool search = view_kind == L"search";
                if (tab->FlatView()) {
                    const auto relative = pulse::path::RelativeParentPath(tab->flat_view_root, full);
                    if (!relative.empty()) tooltip.append(L"  ").append(relative);
                }
                if (search && hidden(K::Path) && !full.empty()) {
                    const size_t slash = full.find_last_of(L'\\');
                    if (slash != std::wstring::npos && slash > 0)
                        tooltip += L"  " + full.substr(0, slash);
                }
                if (hidden(K::Date) && (entry.mtime.dwHighDateTime || entry.mtime.dwLowDateTime))
                    tooltip += L"  " + pulse::l10n::Get(pulse::l10n::StringId::ColumnModified) + L" " +
                               pulse::format::LocalFileTime(entry.mtime);
                if (entry.drive_type != DRIVE_UNKNOWN)
                    tooltip += L"  " + pulse::format::DriveTypeText(entry.drive_type);
            }
            if (const auto* indices = s.places.TagIndicesForPath(full); indices && !indices->empty()) {
                tooltip += pulse::l10n::Get(pulse::l10n::StringId::TooltipTags).c_str();
                bool first = true;
                for (int index : *indices) {
                    if (index < 0 || index >= static_cast<int>(s.places.tags.size())) continue;
                    if (!first) tooltip += L"、";
                    tooltip += s.places.tags[static_cast<size_t>(index)].name;
                    first = false;
                }
            }
            if (const app::StarredItem* starred = s.places.FindStarred(full);
                starred && !starred->badge.empty()) {
                tooltip += pulse::l10n::Get(pulse::l10n::StringId::TooltipBadge).c_str() + starred->badge;
            }
            // Ordinary rows without full_path are drawn from the displayed parent path.
            const std::wstring truncation_key = full.empty() ? entry.name :
                (entry.full_path.empty() ? pulse::path::FriendlyPathText(full) : full);
            return tooltip == name_only && !s.renderer.NameWasTruncated(truncation_key, std::max(0, s.hoverPaneIndex)) ? L"" : tooltip;
        }
        return L"";
    }
    case R::TrayCard: {
        const auto entries = TrayDeckEntries(s.tray, static_cast<size_t>(TrayStackTop(s)),
                                             static_cast<size_t>(TrayDeckCap(s)));
        if (s.hoverControlIndex >= 0 &&
            s.hoverControlIndex < static_cast<int>(entries.size())) {
            std::wstring tip =
                TrayDisplayPath(entries[static_cast<size_t>(s.hoverControlIndex)].item->path);
            if (entries.size() > 1 || TrayItemTotalCount(s.tray) > 1)
                tip += L"\n" + pulse::l10n::Get(pulse::l10n::StringId::TrayFlingHint);
            return tip;
        }
        return L"";
    }
    case R::TrayPrev: return pulse::l10n::Get(pulse::l10n::StringId::TrayPrev);
    case R::TrayNext: return pulse::l10n::Get(pulse::l10n::StringId::TrayNext);
    case R::TrayRelease: return pulse::l10n::Get(pulse::l10n::StringId::Release);
    default: return L"";
    }
}

// Full path of a directory entry (normalized, empty when out of range).
std::wstring EntryFullPath(const app::Tab& tab, int index) {
    if (IsArchiveView(tab.current_path)) return L"";
    if (!tab.snapshot || index < 0 || index >= static_cast<int>(tab.EntryCount())) return L"";
    const fs::DirEntry& e = tab.EntryAt(static_cast<size_t>(index));
    if (e.change_record_only) return L"";
    if (!e.full_path.empty()) return e.full_path;
    if (fs::IsVirtualPath(tab.current_path)) return L"";
    std::wstring full = tab.current_path;
    if (!full.ends_with(L"\\")) full += L"\\";
    full += e.name;
    return full;
}

std::vector<std::wstring> SelectedFullPaths(const app::Tab& tab) {
    std::vector<std::wstring> out;
    if (!tab.snapshot) return out;
    const auto indices = tab.SelectedIndices();
    out.reserve(indices.size());
    for (int index : indices) {
        std::wstring full = EntryFullPath(tab, index);
        if (!full.empty()) out.push_back(std::move(full));
    }
    return out;
}

std::wstring TagDiscoveryKey(std::wstring path) {
    path = fs::NormalizePath(std::move(path));
    for (auto& c : path) c = static_cast<wchar_t>(std::towlower(c));
    return path;
}

void QueueVisibleTagDiscovery(AppState& s) {
    app::Tab* tab = ActiveTab(s);
    if (!tab || tab->loading || !tab->snapshot || tab->EntryCount() == 0) return;

    const D2D1_RECT_F list = ListRect(s);
    const float row_height = s.renderer.RowHeight();
    if (row_height <= 0.0f || list.bottom <= list.top) return;
    const int first = std::max(0, static_cast<int>(std::floor(tab->scroll_y / row_height)) - 1);
    const int visible_count = static_cast<int>(std::ceil((list.bottom - list.top) / row_height)) + 2;
    const int last = first + visible_count;
    const ULONGLONG now = GetTickCount64();
    if (s.tagAdsLastSnapshot == tab->snapshot.get() &&
        s.tagAdsLastViewPath == tab->current_path &&
        s.tagAdsLastFilter == tab->filter_text &&
        s.tagAdsLastFirstRow == first && s.tagAdsLastLastRow == last &&
        now - s.tagAdsLastDiscovery < 1000) {
        return;
    }
    s.tagAdsLastDiscovery = now;
    s.tagAdsLastSnapshot = tab->snapshot.get();
    s.tagAdsLastViewPath = tab->current_path;
    s.tagAdsLastFilter = tab->filter_text;
    s.tagAdsLastFirstRow = first;
    s.tagAdsLastLastRow = last;

    ui::PaneViewModel pane;
    FillAppPaneViewModel(s, pane, *s.pane);
    std::vector<std::pair<std::wstring, uint64_t>> paths;
    constexpr size_t kPendingPathLimit = 256;
    for (int view_row = first; view_row < std::min(last, static_cast<int>(pane.EntryCount())); ++view_row) {
        if (s.tagAdsDiscoveryQueued.size() >= kPendingPathLimit) break;
        const int source = pane.SourceIndex(view_row);
        if (source < 0 || static_cast<size_t>(source) >= tab->EntryCount()) continue;
        const std::wstring full = EntryFullPath(*tab, source);
        if (full.empty() || fs::IsVirtualPath(full) || s.places.TagIndicesForPath(full)) continue;
        const auto& entry = tab->EntryAt(static_cast<size_t>(source));
        const uint64_t version = ((static_cast<uint64_t>(entry.mtime.dwHighDateTime) << 32) |
            entry.mtime.dwLowDateTime) ^ entry.size ^ entry.attrs;
        const std::wstring key = TagDiscoveryKey(full);
        if (key.empty() || s.tagAdsDiscoveryChecked.Contains(key, version, now) ||
            !s.tagAdsDiscoveryQueued.insert(key).second) continue;
        paths.emplace_back(full, version);
    }
    if (paths.empty()) return;

    const HWND notify = s.hwnd;
    const auto queued_paths = paths;
    auto discoveries = std::make_shared<std::vector<TagAdsDiscovery>>();
    if (!s.worker.EnqueueIo([paths = std::move(paths), discoveries] {
        discoveries->reserve(paths.size());
        for (const auto& [path, version] : paths) {
            TagAdsDiscovery discovery;
            discovery.path = path;
            discovery.version = version;
            discovery.records = app::ReadTagAdsV2(path, &discovery.readable);
            if (discovery.readable && discovery.records.empty())
                discovery.legacy_names = app::ReadTagAds(path, &discovery.readable);
            discoveries->push_back(std::move(discovery));
        }
    }, [notify, discoveries] {
        auto payload = std::make_unique<std::vector<TagAdsDiscovery>>(std::move(*discoveries));
        if (notify && PostMessageW(notify, WM_TAG_ADS_DISCOVERED, 0,
                                   reinterpret_cast<LPARAM>(payload.get()))) payload.release();
    })) {
        for (const auto& [path, version] : queued_paths) {
            (void)version;
            s.tagAdsDiscoveryQueued.erase(TagDiscoveryKey(path));
        }
    }
}

// Full path of the focused selected entry (normalized, empty when nothing selected).
std::wstring SelectedFullPath(AppState& s) {
    app::Tab* tab = ActiveTab(s);
    if (!tab) return L"";
    return EntryFullPath(*tab, tab->selected_index);
}

void SyncSavedSearchSidebar(AppState& s) {
    s.sidebar.saved_searches.clear();
    const auto& searches = s.savedSearches.items();
    s.sidebar.saved_searches.reserve(searches.size());
    for (size_t i = 0; i < searches.size(); ++i) {
        app::SidebarEntry entry;
        entry.label = searches[i].name;
        entry.detail = searches[i].root;
        entry.glyph = searches[i].mode == app::SavedSearchMode::Duplicates
            ? L"\xE8EF" : L"\xE721";
        entry.fallback = searches[i].mode == app::SavedSearchMode::Duplicates
            ? L"Dup" : L"Find";
        entry.color = ui::HexColor(searches[i].mode == app::SavedSearchMode::Content
            ? 0x0EA5E9 : searches[i].mode == app::SavedSearchMode::Duplicates
                ? 0xF59E0B : 0x22C55E);
        entry.path = L"pulse:saved-search:" + std::to_wstring(i);
        s.sidebar.saved_searches.push_back(std::move(entry));
    }
}

} // namespace pulse

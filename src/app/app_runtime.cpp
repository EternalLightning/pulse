// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "app_ui_schedule.h"
#include "../ui/operation_center.h"
#include "archive_navigation.h"
#include "../ops/archive.h"
// app_runtime.cpp — extracted from app_main.cpp.
#include "app_internal.h"
#include "../common/frame_profile.h"
#include "cloud_roots.h"
#include "../ui/file_row_tooltip.h"
#include "app_terminal.h"
#include "app_column_view.h"
#include "app_pane_tools.h"
#include "app_surface_scroll.h"
#include "pane_animations.h"
#include "folder_sizes_ui.h"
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
#include "../common/known_folder_labels.h"
#include "../common/path_utils.h"
#include "../common/file_identity.h"
#include "../common/display_path.h"
#include "../common/diagnostics_exporter.h"
#include "snapshot_patch.h"
#include "session.h"
#include "context_menu.h"
#include "status_hint.h"
#include "batch_rename.h"
#include "link_resolve.h"
#include "duplicate_scan.h"
#include "resource.h"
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
    for (const auto* pane : s.window_tabs.VisiblePanes()) {
        const auto& path = pane->view.current_path;
        if (!path.empty() && !fs::IsVirtualPath(path)) paths.push_back(fs::NormalizePath(path));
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
    for (const auto* pane : s.window_tabs.VisiblePanes()) {
        const auto& tab = pane->view;
        if (tab.current_path.empty() || fs::IsVirtualPath(tab.current_path)) continue;
        auto& paths = tab.FlatView() ? flat_paths : normal_paths;
        paths.push_back(tab.current_path);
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
    auto* result = s.pane;
    if (const auto& root = Root(s); root && index >= 0) {
        root->ForEachPane([&](app::Pane& pane) {
            if (index-- == 0) result = &pane;
        });
    }
    return result;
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
// Keep the first visible row in place when late thumbnails change the
// heights above it. A view at the bottom should follow its last row.
static void PreparePhotoRows(AppState& s, ui::PaneViewModel& view, const D2D1_RECT_F& rect, bool focused) {
    if (!view.EntryCount() || view.loading || view.projection_loading) return;
    const auto rows = s.renderer.PaneListRect(view, rect);
    const auto before = s.renderer.MakeFileLayout(view, rows, 0, view.scroll_y);
    const float maximum = before.MaxScrollY();
    const bool bottom = maximum > 0 && view.scroll_y >= maximum - 0.5f;
    const auto range = before.VisibleRange();
    int anchor = range.first;
    while (anchor < range.second && before.ItemRect(anchor).bottom <= rows.top) ++anchor;
    const float previous = before.ItemRect(anchor).top;
    const auto after = s.renderer.MakeFileLayout(view, rows, 0, view.scroll_y, true);
    if (s.scrollbarDragging || view.scroll_y <= 0 || anchor < 0) return;
    const float shift = bottom ? after.MaxScrollY() - view.scroll_y :
        after.ItemRect(anchor).top - previous +
            std::min(view.scroll_y, after.MaxScrollY()) - std::min(view.scroll_y, maximum);
    if (std::abs(shift) < 0.01f) return;
    view.scroll_y += shift;
    if (focused && s.scrollAnimating) {
        s.scrollTargetY = std::max(0.0f, s.scrollTargetY + shift);
        if (s.keyboardScroll) s.keyboardScrollFrom.y += shift;
    }
}

static void FillPaneSlotsImpl(AppState& s, ui::WindowViewModel& vm, bool painting) {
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
    vm.pane.rename_index = s.renameIndex;
    vm.pane.row_action_mask = app::RowActionMask(s.ctxMenuPrefs.builtin_hidden,
        s.ctxMenuPrefs.BuiltinOrder(app::BuiltinMenuSurface::RowButtons));
    s.home_catalog.Fill(vm.pane, &s.places);
    vm.pane.network_discovery_disabled = NetworkDiscoveryDisabled(s);
    if (const auto* tab = ActiveTab(s)) vm.pane.cut_names = s.cutSelection.InFolder(tab->current_path);

    vm.splitters.reserve(splitters.size());
    s.splitterNodes.reserve(splitters.size());
    for (const auto& sp : splitters) {
        vm.splitters.push_back({sp.hit_rect, sp.parent_bounds, sp.orientation == app::SplitOrientation::Vertical});
        s.splitterNodes.push_back(sp.node);
    }
    vm.pane_slots.reserve(laid.size());
    for (const auto& [pane, rect] : laid) {
        const int index = static_cast<int>(vm.pane_slots.size());
        auto& slot = vm.pane_slots.emplace_back();
        slot.rect = rect;
        if (!pane) continue;
        slot.focused = pane == s.pane;
        slot.target = pane == s.targetPane;
        auto& tab = *pane->ActiveTab();
        auto& view = slot.pane;
        if (slot.focused) {
            view = vm.pane;
        } else {
            FillAppPaneViewModel(s, view, *pane);
            view.row_action_mask = vm.pane.row_action_mask;
            view.cut_names = s.cutSelection.InFolder(tab.current_path);
            s.home_catalog.Fill(view, &s.places);
            view.network_discovery_disabled = vm.pane.network_discovery_disabled;
        }
        FillChangePane(s, tab, view, rect);
        if (index == s.hoverPaneIndex) view.hover_index = s.hoverRow;
        if (index == s.stripResizePane) {
            if (s.stripResizing) view.column_strip.resize_column = s.stripResizeColumn;
            if (s.stripHScrolling) view.column_strip.hscroll_pressed = true;
        }
        if (index == s.dropPaneIndex) {
            view.drop_target_index = s.dropRow;
            view.header_drop = s.dropHeader;
        }
        if (painting && IsPhotoView(view.view_mode)) PreparePhotoRows(s, view, rect, slot.focused);
        if (view.is_home || view.file_group_positions || (IsPhotoView(view.view_mode) && !view.projection_loading)) {
            const float maximum = s.renderer.MaxScrollForPane(view, rect);
            tab.scroll_y = view.scroll_y = std::clamp(view.scroll_y, 0.0f, maximum);
            if (slot.focused) {
                vm.pane.scroll_y = view.scroll_y;
                if (view.file_group_positions || IsPhotoView(view.view_mode))
                    s.scrollTargetY = std::min(s.scrollTargetY, maximum);
            }
        }
    }
}
void FillPaneSlots(AppState& s, ui::WindowViewModel& vm) {
    FillPaneSlotsImpl(s, vm, false);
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

static void FillStatusVm(AppState& s, ui::WindowViewModel& vm, const app::CommandContext& context) {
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
        const auto* tab = ActiveTab(s);
        if (!tab || vm.pane.is_home || IsSettingsTab(tab) || tab->listing_failed ||
            s.renameIndex >= 0 || !s.tagRenameId.empty() || s.filterEditing || s.addressEditing || s.addressSearching) return;
        if (context.archive_view && CanEditArchive(*tab)) return;
        bool preview = false;
        if (context.selected_count > 0 && tab->snapshot && tab->selected_index >= 0 &&
            static_cast<size_t>(tab->selected_index) < tab->EntryCount()) {
            const auto entry = tab->EntryAt(tab->selected_index);
            if (entry.change_record_only) return;
            preview = !entry.is_dir && !entry.pc_device && context.selection_filesystem &&
                !context.device_selection && !context.shell_selection;
        }
        vm.status.hint_text = app::ContextStatusHint(context, vm.pane.is_query_search, preview);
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
    ValidatePaneComparison(s);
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
    for (const auto& pane : Panes(s)) {
        auto* tab = pane->ActiveTab();
        if (!tab || !tab->pending_launched_file.waiting_for_projection) continue;
        app::SyncPaneProjection(*tab, &s.places, ProjectionSubmitter(s), false);
        ApplyProjectedLaunchedFileSelection(s, *tab);
    }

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

static void BuildToolbarCommandViews(const app::AppPrefs& prefs, const app::CommandContext& context,
                                     ui::WindowViewModel& vm) {
    vm.toolbar_order.clear();
    for (const int command : prefs.toolbar_order) {
        if (const auto* program = app::FindToolbarProgram(prefs.toolbar_programs, command)) {
            vm.toolbar_commands.push_back({command, app::ToolbarProgramLabel(program->path), app::kToolbarProgramGlyph,
                true, ui::fluent::MenuPictogram::None, false, program->path});
        } else if (app::FindCommandDescriptor(command)) {
            const auto item = app::BuildCommandMenuItem(command, context);
            vm.toolbar_commands.push_back({command, item.text, item.glyph, item.enabled, item.pictogram, item.checked, {}});
        } else continue;
        vm.toolbar_order.push_back(command);
    }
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
            s.renderer.NavigationWidth(static_cast<float>(s.compositor.Width())), s.scale);
    s.sidebarStarredAnimation.Tick(s.starredExpanded, fold_now, animate_sidebar && starred_disclosure_visible,
                                   ui::BinaryTransition::kDisclosureMs);
    const float starred_progress = s.sidebarStarredAnimation.value;
    ui::WindowViewModel vm = app::BuildWindowViewModel(*s.pane, s.sidebar,
        s.pane->focused, s.maximized, s.darkMode, &s.places, s.sidebarCollapsedMask,
        s.sidebarHiddenMask, starred_disclosure_visible && starred_progress > 0.0f, &s.sidebarOrder,
        s.sidebarQuickAccessHiddenMask, include_status, ProjectionSubmitter(s));
    vm_profile.Mark(profile::VmPhase::Base);
    vm.details_motion_sampled = true;
    const auto command_context = BuildCommandContext(s);
    BuildToolbarCommandViews(s.appPrefs, command_context, vm);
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
    const auto activity = OperationCenterActivity(s);
    vm.operation_count = activity.count;
    vm.operation_failed = activity.failed;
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
    FillTabStripView(s, vm);
    vm.vertical_tabs = s.appPrefs.vertical_tabs;
    s.renderer.SetVerticalTabs(vm, static_cast<float>(s.compositor.Height()));
    vm_profile.Mark(profile::VmPhase::Tabs);
    vm.settings_list_smart_date = s.appPrefs.list_smart_date;
    vm.settings_list_zebra_rows = s.appPrefs.list_zebra_rows;
    vm.settings_list_size_bar = s.appPrefs.list_size_bar;
    vm.settings_auto_folder_size = s.appPrefs.auto_folder_size;
    vm.settings_folder_sort = s.appPrefs.folder_sort_mode;
    vm.settings_image_folder_view = s.appPrefs.image_folder_view;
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
    if (include_status) FillStatusVm(s, vm, command_context);
    vm_profile.Mark(profile::VmPhase::Status);
    vm.pane.drop_target_index = s.dropRow;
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
    if (s.tabDrag.split_target && s.tabDrag.split_index >= 0 &&
        static_cast<size_t>(s.tabDrag.split_index) < vm.tabs.size() &&
        vm.tabs[s.tabDrag.split_index].identity == s.tabDrag.split_target) {
        vm.hover_region = ui::HitTestResult::Tab;
        vm.hover_control_index = s.tabDrag.split_index;
        vm.drag_badge = s.tabDrag.stacked ? l10n::Pick(L"上下分栏", L"Split top and bottom")
                                          : l10n::Pick(L"左右分栏", L"Split side by side");
        const auto& title = vm.tabs[s.tabDrag.split_index].title;
        if (!title.empty()) vm.drag_badge += L" · " + title;
        vm.drag_badge_x = static_cast<float>(s.tabDrag.split_point.x);
        vm.drag_badge_y = static_cast<float>(s.tabDrag.split_point.y);
    }
    vm.hover_sub_index = s.hoverSubIndex;
    vm.hover_pane_index = s.hoverPaneIndex;
    vm.column_resize_pressed = s.columnResize.drag.Active();
    vm.tooltip_text = s.tooltipText;
    vm.tooltip_x = static_cast<float>(s.hoverPoint.x);
    vm.tooltip_y = static_cast<float>(s.hoverPoint.y);
    vm_profile.Mark(profile::VmPhase::Other);
    const auto& current = *s.pane->ActiveTab();
    FillSettingsView(s, current, vm);
    FillPaneSlotsImpl(s, vm, include_status);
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
    vm.wallpaper_blur = s.appPrefs.wallpaper_blur;
    vm.safe_mode = s.safeMode;
    vm.archive_view = IsArchiveView(current.current_path);
    vm.can_edit_archive = vm.archive_view && CanEditArchive(current);
    vm.can_group = !current.current_path.empty() && !fs::IsVirtualPath(current.current_path) && !vm.archive_view;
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
// every hover needs a name hint. NavigationWidth returns pixels (the
// upstream DIP-scaling fix), which is what the rail test expects.
bool SidebarRailActive(const AppState& s) {
    return ui::SidebarRailLayout(
        s.renderer.NavigationWidth(static_cast<float>(s.compositor.Width())), s.scale);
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
    const auto with_keys = [&](I id, int command, int alternate = app::CmdNone) {
        auto label = text(id);
        for (const int binding : {command, alternate}) {
            if (binding == app::CmdNone) continue;
            const auto keys = app::CommandShortcutText(app::EffectiveCommandShortcut(binding));
            if (!keys.empty()) label += L"  " + keys;
        }
        return label;
    };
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
    case R::TabClose: return with_keys(I::TooltipCloseTab, app::CmdTabClose);
    case R::Tab: {
        if (!s.pane) return L"";
        int i = s.hoverControlIndex;
        if (s.tabDrag.active && i >= 0 && i < static_cast<int>(s.tabDrag.order.size()))
            i = s.tabDrag.order[static_cast<size_t>(i)];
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
    case R::TabNew: return with_keys(I::TooltipNewTab, app::CmdNewTab);
    case R::ThemeToggle: return text(I::TooltipToggleTheme);
    case R::SettingsButton: return text(I::Settings);
    case R::HomeButton: return text(I::Home);
    case R::HomeCard: return s.hoverLabel + L"  " + s.hoverPath;
    case R::HomeCustomize: return l10n::Pick(L"自定义快捷访问", L"Customize quick access");
    case R::SettingsFind: return text(I::SettingsFind);
    case R::SettingsNav: {
        if (s.hoverControlIndex == 10) return l10n::Pick(L"快捷键", L"Shortcuts");
        if (s.hoverControlIndex == 11) return l10n::Pick(L"快捷访问", L"Quick access");
        if (s.hoverControlIndex == 13) return text(I::SettingsFileCheck);
        if (s.hoverControlIndex == 12) return text(I::SettingsCreateLink);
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
    case R::SettingsImageFolderView: return text(I::ImageFolderView);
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
    case R::NavBack: return with_keys(I::Back, app::CmdBack);
    case R::NavForward: return text(I::Forward);
    case R::NavUp: return text(I::Up);
    case R::NavRefresh: return with_keys(I::Refresh, app::CmdRefresh, app::CmdRefreshAlternate);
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
    case R::Extract: return text(I::ArchiveExtract) + L"…";
    case R::ExtractAll: return text(I::ArchiveExtractAll) + L"…";
    case R::ArchiveAdd: return l10n::Pick(L"添加…", L"Add…");
    case R::ArchiveDelete: return l10n::Pick(L"删除…", L"Delete…");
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
    case R::PaneErrorCopyDetails: return l10n::Pick(L"复制路径和错误详情", L"Copy path and error details");
    case R::PaneErrorGoUp: return text(I::Up) + L"  Alt+↑";
    case R::PaneEmptyRetry: {
        const auto keys = app::CommandShortcutText(app::EffectiveCommandShortcut(app::CmdRefresh));
        return text(I::LockedItemRetry) + (keys.empty() ? L"" : L"  " + keys);
    }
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
            return ui::FileRowTooltip(s.renderer, entry, {tab->current_path, tab->EffectiveViewMode(),
                &s.places, app::IsUnderCloudFilesRoot, std::max(0, s.hoverPaneIndex),
                tab->FlatView() ? &tab->flat_view_root : nullptr});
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

static std::wstring SnapshotEntryPath(const app::Tab& tab, int index, FileIdentity* identity) {
    if (IsArchiveView(tab.current_path)) return L"";
    if (!tab.snapshot || index < 0 || index >= static_cast<int>(tab.EntryCount())) return L"";
    const fs::DirEntry& e = tab.EntryAt(static_cast<size_t>(index));
    if (e.change_record_only) return L"";
    if (identity) *identity = e.identity;
    if (!e.full_path.empty()) return e.full_path;
    if (fs::IsVirtualPath(tab.current_path)) return L"";
    std::wstring full = tab.current_path;
    if (!full.ends_with(L"\\")) full += L"\\";
    full += e.name;
    return full;
}

std::wstring EntryFullPath(const app::Tab& tab, int index) {
    return SnapshotEntryPath(tab, index, nullptr);
}

std::vector<std::wstring> SelectedFullPaths(const app::Tab& tab, std::vector<FileIdentity>* identities) {
    std::vector<std::wstring> out;
    if (identities) identities->clear();
    if (!tab.snapshot) return out;
    const auto indices = tab.SelectedIndices();
    out.reserve(indices.size());
    if (identities) identities->reserve(indices.size());
    for (int index : indices) {
        FileIdentity identity;
        std::wstring full = SnapshotEntryPath(tab, index, identities ? &identity : nullptr);
        if (full.empty()) continue;
        out.push_back(std::move(full));
        if (identities) identities->push_back(identity);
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

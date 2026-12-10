// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "archive_navigation.h"
#include "../ui/operation_center.h"
#include "context_menu_settings_drag.h"
#include "system_ctx_preview_drag.h"
// app_input.cpp — extracted from app_main.cpp.
#include "quick_access.h"
#include "sidebar_pin_menu.h"
#include "tab_shortcuts.h"
#include "tab_transfer.h"
#include "app_internal.h"
#include "app_terminal.h"
#include "details_columns_ui.h"
#include "../ui/toolbar_layout.h"
#include "../ui/command_icons.h"
#include "app_hover.h"
#include "app_network_locations.h"
#include "app_column_view.h"
#include "app_surface_scroll.h"
#include "../ui/animation_clock.h"
#include "pane_animations.h"
#include "app_visual_animation.h"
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
#include "../common/path_utils.h"
#include "../fs/drive_kind.h"
#include "../common/diagnostics_exporter.h"
#include "snapshot_patch.h"
#include "session.h"
#include "context_menu.h"
#include "batch_rename.h"
#include "blank_pane_click.h"
#include "details_attribute_toggle.h"
#include "../common/file_operation_error.h"
#include "link_resolve.h"
#include "header_drop_effect.h"
#include "app_drop_shortcuts.h"
#include "settings_value_dialog.h"
#include "resource.h"
#include "../ops/clipboard.h"
#include "../ops/drop_staging.h"
#include "../ipc/ctx_menu_util.h"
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
#include <unordered_set>
#include <utility>

using namespace pulse;

namespace pulse {
namespace {
bool internal_file_drag = false;

bool EndDetailsPanelResize(AppState& s) {
    if (!std::exchange(s.detailsPanelResizing, false)) return false;
    if (std::exchange(s.terminalPanelResizing, false)) {
        const auto width = std::exchange(s.core.terminal_panel_resize_width, std::nullopt);
        if (width && *width != s.appPrefs.terminal_panel_width) {
            s.appPrefs.terminal_panel_width = *width;
            if (!s.shot.active && !s.menushot) s.appPrefs.ScheduleSave(GetTickCount64());
        }
    }
    return true;
}

void SaveResizedColumns(AppState& s) {
    if (!s.columnResizing) return;
    const auto* pane = PaneAtSlot(s, s.columnResizePane);
    const auto* tab = pane ? pane->ActiveTab() : nullptr;
    if (tab) RememberFolderColumns(s, *tab);
}

DWORD FileDropEffect(const AppState& s, const std::vector<std::wstring>& sources,
                     const std::wstring& destination, DWORD keys, DWORD allowed, DWORD preferred) {
    if (sources.empty()) return DROPEFFECT_NONE;
    if (app::ShortcutDropRequested(keys)) {
        if (!app::CanCreateDropShortcuts(sources, destination)) return DROPEFFECT_NONE;
        if (allowed & DROPEFFECT_LINK) return DROPEFFECT_LINK;
    }
    DWORD effect = ui::ComputeDropEffect(keys, sources.front(), destination,
        allowed & (DROPEFFECT_COPY | DROPEFFECT_MOVE), preferred);
    if (effect != DROPEFFECT_MOVE || internal_file_drag || s.trayDrag.active ||
        !(allowed & DROPEFFECT_COPY) || (keys & MK_SHIFT) || preferred == DROPEFFECT_MOVE) return effect;
    const auto temp = ops::TempDirectory();
    const auto stage = ops::DropStageRoot();
    if (!temp.empty() && std::all_of(sources.begin(), sources.end(), [&](const auto& source) {
            return ops::IsTemporaryDropSource(source, temp, stage);
        })) effect = DROPEFFECT_COPY;
    return effect;
}

bool IsRedundantFileDrop(const std::vector<std::wstring>& sources, const std::wstring& destination,
                         const std::wstring& row_path, DWORD effect) {
    if (sources.empty()) return false;
    const auto without_trailing_slash = [](std::wstring_view value) {
        while (value.ends_with(L'\\')) value.remove_suffix(1);
        return value;
    };
    const auto normalized_destination = fs::NormalizePath(destination);
    const auto target = without_trailing_slash(normalized_destination);
    const auto normalized_row = fs::NormalizePath(row_path);
    const auto row = without_trailing_slash(normalized_row);
    bool all_in_target = effect != DROPEFFECT_LINK;
    for (const auto& source : sources) {
        const auto normalized_source = fs::NormalizePath(source);
        const auto item = without_trailing_slash(normalized_source);
        if (path::EqualInsensitive(item, target) || (!row.empty() && path::EqualInsensitive(item, row)))
            return true;
        if (all_in_target) {
            const auto parent = fs::ParentPath(std::wstring(item));
            all_in_target = path::EqualInsensitive(without_trailing_slash(parent), target);
        }
    }
    return all_in_target;
}
}
bool HandleBrowserNavigation(AppState& s, LPARAM command) {
    switch (GET_APPCOMMAND_LPARAM(command)) {
    case APPCOMMAND_BROWSER_BACKWARD:
        GoBack(s);
        return true;
    case APPCOMMAND_BROWSER_FORWARD:
        GoForward(s);
        return true;
    default:
        return false;
    }
}

bool UpdateSplitterDrag(AppState& s, int mx, int my) {
    if (!s.splitterDragging) return false;
    if ((GetKeyState(VK_LBUTTON) & 0x8000) == 0) {
        s.splitterDragging = false;
        s.splitterDragIndex = -1;
        return true;
    }
    if (s.splitterDragIndex < 0 ||
        s.splitterDragIndex >= static_cast<int>(s.splitterNodes.size())) {
        return true;
    }
    app::SplitContainer* node = s.splitterNodes[static_cast<size_t>(s.splitterDragIndex)];
    if (!node) return true;
    app::ApplySplitRatio(*node, s.splitterParentBounds, 8.0f * s.scale,
                         static_cast<float>(mx), static_cast<float>(my));
    s.hoverRegion = static_cast<int>(ui::HitTestResult::Splitter);
    s.hoverControlIndex = s.splitterDragIndex;
    return true;
}
static void ResetDropTarget(AppState& s) {
    s.dropRow = -1;
    s.dropPaneIndex = -1;
    s.dropHeader = false;
    s.dropBreadcrumb = -1;
    s.dropSidebar = -1;
    s.dropTray = false;
    s.dropBadge.clear();
    s.dropDestDir.clear();
}

void ClearDropFeedback(AppState& s) {
    ClearHeaderDropHint(*s.header_drop_query);
    ResetDropTarget(s);
    s.springRow = -1;
    s.springStart = 0;
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

std::wstring BaseName(const std::wstring& path) {
    std::wstring_view v = path;
    if (v.size() > 1 && v.back() == L'\\') v.remove_suffix(1);
    auto pos = v.find_last_of(L"\\/");
    return std::wstring(pos != std::wstring::npos ? v.substr(pos + 1) : v);
}

bool PointOnPaneHeader(const AppState& s, const ui::WindowViewModel& vm,
                              int pane_index, float x, float y) {
    D2D1_RECT_F rc{};
    if (pane_index >= 0 && pane_index < static_cast<int>(vm.pane_slots.size())) {
        rc = vm.pane_slots[static_cast<size_t>(pane_index)].rect;
    } else if (vm.pane_slots.empty() && pane_index == 0) {
        rc = s.renderer.ContentRect(static_cast<float>(s.compositor.Width()),
                                    static_cast<float>(s.compositor.Height()));
    } else {
        return false;
    }
    const float header = s.renderer.PaneHeaderHeight();
    return x >= rc.left && x < rc.right && y >= rc.top && y < rc.top + header;
}

void HandleHeaderDropResult(AppState& s) {
    std::optional<HeaderDropResult> result;
    {
        std::lock_guard lock(s.header_drop_query->mutex);
        result = std::move(s.header_drop_query->result);
        s.header_drop_query->result.reset();
    }
    if (s.exit_requested) return;
    if (!result) {
        if (s.dropTarget) s.dropTarget->RefreshDragFeedback();
        return;
    }
    const auto lifetime = result->pane_lifetime.lock();
    if (!lifetime) return;
    app::Pane* pane = PaneAtSlot(s, result->pane_slot);
    if (!pane || pane != result->pane || pane->lifetime_token != lifetime ||
        pane->ActiveTab()->view_generation != result->view_generation ||
        pane->ActiveTab()->current_path != result->pane_path) return;
    if (!result->folder.empty()) {
        if (pane != s.pane) FocusPane(s, pane);
        if (_wcsicmp(pane->ActiveTab()->current_path.c_str(), result->folder.c_str()) != 0)
            NavigateTo(s, result->folder);
        else InvalidateRect(s.hwnd, nullptr, FALSE);
        return;
    }
    if (app::RunHeaderDropFallback(result->accepted_effect, result->fallback_effect, [&] {
        ops::OpRequest request;
        request.type = ops::OpType::Copy;
        request.dest_dir = fs::NormalizePath(result->pane_path);
        for (const auto& source : result->sources) request.sources.push_back(fs::NormalizePath(source));
        SubmitWithConflictResolution(s, std::move(request));
    })) return;
    wchar_t error[128]{};
    swprintf_s(error, l10n::Get(l10n::StringId::ErrorCodeFormat).c_str(), ERROR_NOT_SUPPORTED);
    s.notification_toast.Show(s.hwnd, l10n::Get(l10n::StringId::OpCopyFailed),
        (result->sources.empty() ? std::wstring() : result->sources.front() + L"\n") + error, false);
}

namespace {
bool QueueHeaderDrop(AppState& s, const std::vector<std::wstring>& sources,
                             app::Pane& pane, int pane_slot, DWORD accepted, DWORD keys, DWORD allowed, DWORD preferred) {
    HeaderDropResult intent;
    intent.pane = &pane;
    intent.pane_slot = pane_slot;
    intent.pane_lifetime = pane.lifetime_token;
    intent.view_generation = pane.ActiveTab()->view_generation;
    intent.pane_path = pane.ActiveTab()->current_path;
    intent.sources = sources;
    intent.accepted_effect = accepted;
    if (!intent.pane_path.empty() && !fs::IsVirtualPath(intent.pane_path))
        intent.fallback_effect = FileDropEffect(s, sources, intent.pane_path, keys, allowed, preferred);

    // External archive managers can remove their temporary shortcut on Drop return.
    if (!internal_file_drag && !s.trayDrag.active) {
        const auto temp = ops::TempDirectory();
        if (!temp.empty()) {
            std::vector<std::wstring> prepared;
            const auto staged = ops::StageDropSourcesOnWorker(s.hwnd, sources, temp, ops::DropStageRoot(), prepared);
            if (staged.error) {
                wchar_t error[128]{};
                swprintf_s(error, l10n::Get(l10n::StringId::ErrorCodeFormat).c_str(), staged.error);
                s.notification_toast.Show(s.hwnd, l10n::Get(l10n::StringId::OpCopyFailed),
                    staged.source + L"\n" + error, false);
                return false;
            }
            intent.sources = std::move(prepared);
        }
    }
    const HWND hwnd = s.hwnd;
    const std::weak_ptr<HeaderDropQueryState> weak = s.header_drop_query;
    uint64_t generation = 0;
    {
        std::lock_guard lock(s.header_drop_query->mutex);
        generation = s.header_drop_query->generation;
    }
    try {
        return s.worker.EnqueueIo([weak, hwnd, generation, intent = std::move(intent)]() mutable {
            const auto cancelled = [weak, generation, lifetime = intent.pane_lifetime] {
                const auto state = weak.lock();
                if (!state || lifetime.expired()) return true;
                std::lock_guard lock(state->mutex);
                return state->generation != generation;
            };
            intent.folder = ui::FirstDroppableFolder(intent.sources, cancelled);
            for (const auto& source : intent.sources) {
                if (!intent.folder.empty() || cancelled()) break;
                if (!ui::LooksLikeFolderShortcut(source)) continue;
                fs::DirEntry entry;
                if (app::ResolveLink(source, entry, cancelled) && entry.link_target_is_dir) {
                    intent.folder = std::move(entry.link_target);
                    break;
                }
            }
            if (cancelled()) return;
            if (const auto state = weak.lock()) {
                std::lock_guard lock(state->mutex);
                if (state->generation != generation) return;
                state->result = std::move(intent);
                PostMessageW(hwnd, WM_HEADER_DROP_RESULT, 0, 0);
            }
        });
    } catch (...) {
        return false;
    }
}
}

// Resolves the drop target under pt (client coords), updates feedback state,
// and returns the DROPEFFECT_* to report back. Also drives the 800ms
// spring-loaded folder enter and Esc-back.
static DWORD ResolveDropTargetImpl(AppState& s, const std::vector<std::wstring>& sources,
                                  POINT pt, DWORD key_state, DWORD allowed, DWORD preferred,
                                  bool virtual_files) {
    ResetDropTarget(s);

    // Esc after a spring-loaded enter: go back instead of cancelling (self drags).
    if ((GetAsyncKeyState(VK_ESCAPE) & 0x8000) && s.springEntered) {
        GoBack(s);
        s.springEntered = false;
        return DROPEFFECT_NONE;
    }

    ui::WindowViewModel vm = BuildVm(s);
    D2D1_RECT_F rect = D2D1::RectF(0, 0, (float)s.compositor.Width(), (float)s.compositor.Height());
    ui::HitTestResult hit = s.renderer.HitTest(vm, rect, (float)pt.x, (float)pt.y);

    app::Pane* hitPane = PaneAtSlot(s, hit.pane_index);
    app::Tab* tab = hitPane ? hitPane->ActiveTab() : ActiveTab(s);
    if (!tab) return DROPEFFECT_NONE;

    std::wstring destName;
    std::wstring row_path;
    if (hit.region == ui::HitTestResult::ColumnStripRow ||
        hit.region == ui::HitTestResult::ColumnStripBlank) {
        if (hit.region == ui::HitTestResult::ColumnStripBlank || hit.index >= 0)
            s.dropDestDir = ColumnStripDropDirectory(*tab, hit.sub_index,
                hit.region == ui::HitTestResult::ColumnStripRow ? hit.index : -1,
                virtual_files ? nullptr : &row_path);
        s.dropPaneIndex = hit.pane_index;
        destName = BaseName(s.dropDestDir);
        s.springRow = -1;
    } else if (hit.region == ui::HitTestResult::ColumnStripDivider ||
               hit.region == ui::HitTestResult::ColumnStripHScroll) {
        s.springRow = -1;
    } else if (hit.region == ui::HitTestResult::Row && hit.index >= 0 &&
        tab->snapshot && hit.index < (int)tab->EntryCount() &&
        tab->EntryAt(hit.index).is_dir) {
        if (tab->EntryAt(hit.index).change_record_only) return DROPEFFECT_NONE;
        std::wstring full = EntryFullPath(*tab, hit.index);
        if (full.empty()) return DROPEFFECT_NONE;
        s.dropDestDir = full;
        s.dropRow = hit.index;
        s.dropPaneIndex = hit.pane_index;
        destName = tab->EntryAt(hit.index).name;
    } else if (hit.region == ui::HitTestResult::BreadcrumbSegment && !hit.path.empty()) {
        s.dropDestDir = hit.path;
        s.dropBreadcrumb = hit.index;
        destName = BaseName(hit.path);
        s.springRow = -1;
    } else if (hit.region == ui::HitTestResult::SidebarItem && !hit.path.empty()) {
        if (hit.path.starts_with(L"pulse:tag:")) {
            s.dropDestDir = hit.path;
            s.dropSidebar = hit.index;
            destName.clear();
            s.springRow = -1;
            s.dropBadge = l10n::Get(l10n::StringId::DropTag).c_str();
            s.dropBadgeX = (float)pt.x;
            s.dropBadgeY = (float)pt.y;
            InvalidateRect(s.hwnd, nullptr, FALSE);
            return DROPEFFECT_COPY;
        }
        if (hit.path.starts_with(L"pulse:workspace:")) {
            std::wstring kind, rest;
            app::ParsePulsePath(hit.path, &kind, &rest);
            int wi = _wtoi(rest.c_str());
            if (wi >= 0 && wi < static_cast<int>(s.places.workspaces.size()))
                s.dropDestDir = s.places.workspaces[static_cast<size_t>(wi)].root;
            else
                s.dropDestDir.clear();
        } else if (hit.path.starts_with(L"pulse:")) {
            s.dropDestDir.clear();
        } else {
            s.dropDestDir = hit.path;
        }
        s.dropSidebar = hit.index;
        destName = BaseName(s.dropDestDir.empty() ? hit.path : s.dropDestDir);
        s.springRow = -1;
    } else if (hit.pane_index >= 0 &&
               PointOnPaneHeader(s, vm, hit.pane_index,
                                 static_cast<float>(pt.x), static_cast<float>(pt.y))) {
        // Drag a folder onto a pane title bar (path + nav/view) to open it there.
        const std::wstring folder = virtual_files || app::ShortcutDropRequested(key_state)
            ? std::wstring() : HeaderDropHint(s.header_drop_query, s.worker, s.hwnd, sources);
        if (!folder.empty()) {
            s.dropHeader = true;
            s.dropPaneIndex = hit.pane_index;
            s.dropDestDir = folder;
            destName = BaseName(folder);
            s.springRow = -1;
            s.dropBadge = l10n::Get(l10n::StringId::DropOpen).c_str() + destName;
            s.dropBadgeX = (float)pt.x;
            s.dropBadgeY = (float)pt.y;
            InvalidateRect(s.hwnd, nullptr, FALSE);
            return app::HeaderDropNavigationEffect(allowed);
        }
        s.dropDestDir = tab->current_path;
        s.dropPaneIndex = hit.pane_index;
        destName = BaseName(tab->current_path);
        s.springRow = -1;
    } else if (hit.pane_index >= 0 ||
               hit.region == ui::HitTestResult::Row ||
               hit.region == ui::HitTestResult::Pane ||
               hit.region == ui::HitTestResult::PaneHeader ||
               hit.region == ui::HitTestResult::ColumnHeader ||
               hit.region == ui::HitTestResult::FilterBox ||
               hit.region == ui::HitTestResult::Scrollbar) {
        if (!virtual_files && hit.region == ui::HitTestResult::Row) row_path = EntryFullPath(*tab, hit.index);
        s.dropDestDir = tab->current_path;
        s.dropPaneIndex = hit.pane_index;
        destName = BaseName(tab->current_path);
        s.springRow = -1;
    }
    // Tray zone: bottom card of the sidebar = staging, not a move.
    D2D1_RECT_F sb = s.renderer.SidebarRect(rect.right, rect.bottom);
    if (s.dropDestDir.empty() && pt.x < sb.right) {
        ui::WindowViewModel trayVm = BuildVm(s);
        D2D1_RECT_F trayRc = s.renderer.StagingTrayRect(trayVm, rect.right, rect.bottom);
        if (pt.x >= trayRc.left && pt.x < trayRc.right &&
            pt.y >= trayRc.top && pt.y < trayRc.bottom) {
            s.dropTray = true;
            s.springRow = -1;
            s.dropBadge = l10n::Get(l10n::StringId::DropStage).c_str();
            s.dropBadgeX = (float)pt.x;
            s.dropBadgeY = (float)pt.y;
            InvalidateRect(s.hwnd, nullptr, FALSE);
            return DROPEFFECT_COPY; // staging never moves the source
        }
    }
    const DWORD effect = s.dropDestDir.empty() ? DROPEFFECT_NONE : virtual_files ? (allowed & DROPEFFECT_COPY)
        : FileDropEffect(s, sources, s.dropDestDir, key_state, allowed, preferred);
    if (effect == DROPEFFECT_NONE || (!virtual_files &&
        IsRedundantFileDrop(sources, s.dropDestDir, row_path, effect))) {
        ResetDropTarget(s);
        s.springRow = -1;
        InvalidateRect(s.hwnd, nullptr, FALSE);
        return DROPEFFECT_NONE;
    }

    if (s.dropRow >= 0) {
        // Spring-load only when the folder can accept the drag.
        if (s.springRow != s.dropRow) {
            s.springRow = s.dropRow;
            s.springStart = GetTickCount64();
        } else if (!s.springEntered && GetTickCount64() - s.springStart >= 800) {
            const auto folder = s.dropDestDir;
            s.springEntered = true;
            s.springRow = -1;
            if (hitPane && hitPane != s.pane) FocusPane(s, hitPane);
            NavigateTo(s, folder, ui::SurfaceMotion::Forward);
            return DROPEFFECT_NONE;
        }
    }
    s.dropBadge = (effect == DROPEFFECT_LINK ? l10n::Get(l10n::StringId::DropLink).c_str() :
        effect == DROPEFFECT_MOVE ? l10n::Get(l10n::StringId::DropMove).c_str() :
        l10n::Get(l10n::StringId::DropCopy).c_str()) + destName;
    s.dropBadgeX = (float)pt.x;
    s.dropBadgeY = (float)pt.y;
    InvalidateRect(s.hwnd, nullptr, FALSE);
    return effect;
}

DWORD ResolveDropTarget(AppState& s, const std::vector<std::wstring>& sources,
                        POINT pt, DWORD key_state, DWORD allowed, DWORD preferred) {
    return ResolveDropTargetImpl(s, sources, pt, key_state, allowed, preferred, false);
}

std::wstring ResolveVirtualDropTarget(AppState& s, POINT pt, DWORD key_state,
                                      DWORD allowed, DWORD preferred) {
    if (allowed & DROPEFFECT_COPY) {
        const DWORD effect = ResolveDropTargetImpl(s, {}, pt, key_state, allowed, preferred, true);
        const auto* pane = s.dropSidebar >= 0 ? nullptr : PaneAtSlot(s, s.dropPaneIndex);
        const auto* tab = pane ? pane->ActiveTab() : nullptr;
        if (effect == DROPEFFECT_COPY && !s.dropTray && !s.dropHeader &&
            !s.dropDestDir.empty() && !fs::IsVirtualPath(s.dropDestDir) &&
            (!tab || !tab->net_readonly)) return s.dropDestDir;
    }
    ClearDropFeedback(s);
    return {};
}

DWORD DropExecute(AppState& s, const std::vector<std::wstring>& sources,
                         POINT pt, DWORD key_state, DWORD allowed, DWORD preferred) {
    {
        std::lock_guard lock(s.header_drop_query->mutex);
        ++s.header_drop_query->generation;
        s.header_drop_query->result.reset();
    }
    // Resolve once more for the final position.
    DWORD effect = ResolveDropTarget(s, sources, pt, key_state, allowed, preferred);
    std::wstring dest = s.dropDestDir;
    bool tray = s.dropTray;
    const bool header = s.dropHeader;
    const int header_pane = s.dropPaneIndex;
    ClearDropFeedback(s);
    s.springEntered = false;

    if (header) {
        if (effect == DROPEFFECT_NONE) return DROPEFFECT_NONE;
        if (app::Pane* pane = PaneAtSlot(s, header_pane))
            return QueueHeaderDrop(s, sources, *pane, header_pane, effect, key_state, allowed, preferred)
                ? effect : DROPEFFECT_NONE;
        return DROPEFFECT_NONE;
    }

    if (tray) {
        const bool move = ops::PreferredEffectIsCut(preferred);
        const auto collect = [&](const std::vector<std::wstring>& prepared) {
            std::vector<std::wstring> paths;
            for (const auto& path : prepared) paths.push_back(fs::NormalizePath(path));
            s.tray.Collect(paths, move);
            ops::WriteClipboard(prepared, move);
        };
        const auto temp = !internal_file_drag && !s.trayDrag.active ? ops::TempDirectory() : std::wstring();
        if (temp.empty()) collect(sources);
        else {
            const auto staged = ops::SubmitStagedDrop(sources, temp, ops::DropStageRoot(), collect, s.hwnd);
            if (staged.error) {
                wchar_t error[128]{};
                swprintf_s(error, l10n::Get(l10n::StringId::ErrorCodeFormat).c_str(), staged.error);
                s.notification_toast.Show(s.hwnd, l10n::Get(l10n::StringId::OpCopyFailed),
                    staged.source + L"\n" + error, false);
                return DROPEFFECT_NONE;
            }
        }
        InvalidateRect(s.hwnd, nullptr, FALSE);
        return DROPEFFECT_COPY;
    }
    if (dest.starts_with(L"pulse:tag:")) {
        std::wstring kind, rest;
        app::ParsePulsePath(dest, &kind, &rest);
        const int ti = s.places.FindTagIndex(s.places.ResolveTagRef(rest));
        std::vector<app::TagAdsUpdate> ads_updates;
        s.places.SetTaggedBatch(ti, sources, true, &ads_updates);
        QueueTagAds(s, std::move(ads_updates));
        InvalidateRect(s.hwnd, nullptr, FALSE);
        return DROPEFFECT_COPY;
    }
    if (effect == DROPEFFECT_LINK && (allowed & DROPEFFECT_LINK)) {
        return QueueDropShortcuts(s, sources, dest) ? DROPEFFECT_LINK : DROPEFFECT_NONE;
    }
    if (dest.empty() || fs::IsVirtualPath(dest) || !(effect & allowed) ||
        (effect != DROPEFFECT_COPY && effect != DROPEFFECT_MOVE)) return DROPEFFECT_NONE;

    const std::wstring temp_dir = internal_file_drag || s.trayDrag.active
        ? std::wstring() : ops::TempDirectory();
    const std::wstring stage_root = ops::DropStageRoot();
    bool submitted = false;
    const auto submit = [&](const std::vector<std::wstring>& prepared) {
        ops::OpRequest req;
        req.type = effect == DROPEFFECT_MOVE ? ops::OpType::Move : ops::OpType::Copy;
        req.dest_dir = fs::NormalizePath(dest);
        for (const auto& source : prepared) req.sources.push_back(fs::NormalizePath(source));
        submitted = SubmitWithConflictResolution(s, std::move(req));
    };
    if (!temp_dir.empty() && effect == DROPEFFECT_COPY) {
        const auto result = ops::SubmitStagedDrop(sources, temp_dir, stage_root, submit, s.hwnd);
        if (result.error) {
            wchar_t error[128]{};
            swprintf_s(error, l10n::Get(l10n::StringId::ErrorCodeFormat).c_str(), result.error);
            s.notification_toast.Show(s.hwnd, l10n::Get(l10n::StringId::OpCopyFailed),
                result.source + L"\n" + error, false);
            return DROPEFFECT_NONE;
        }
    } else submit(sources);
    return submitted ? effect : DROPEFFECT_NONE;
}

// Starts the modal OLE drag-out for the selected entries.
void StartDragOut(AppState& s) {
    if(DeferContentSelection(s,[](AppState& v){if(GetKeyState(VK_LBUTTON)&0x8000) StartDragOut(v);})) return;
    app::Tab* tab = ActiveTab(s);
    if (!tab || !tab->snapshot) return;
    std::vector<std::wstring> paths = SelectedFullPaths(*tab);
    if (paths.empty() || std::any_of(paths.begin(), paths.end(), path::IsDriveRootPath)) return;
    for (auto& path : paths) path = ClipboardPath(path);

    s.clickCollapseIndex = -1;
    CancelScrollAnimation(s); // DoDragDrop's modal loop coexists with on-demand render
    const bool high_contrast = ui::IsHighContrast();
    const auto theme = high_contrast ? ui::MakeHighContrastTheme() : ui::MakeTheme(s.darkMode, s.accentColor);
    ui::PaneViewModel pane;
    FillAppPaneViewModel(s, pane, *s.pane);
    const HBITMAP preview = s.renderer.CreateDragPreview(pane, tab->selected_index, theme);
    internal_file_drag = true;
    DWORD effect = ui::DoFileDragDrop(paths, DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK,
        [&s] { return s.springEntered; }, s.hwnd, preview, high_contrast ? 255 : 220);
    if (preview) DeleteObject(preview);
    internal_file_drag = false;
    s.springEntered = false;
    ClearDropFeedback(s);
    if (effect == DROPEFFECT_MOVE) {
        // The target took the file; refresh the listing.
        s.store.MarkDirty(tab->current_path);
        RefreshActiveTab(s, RefreshReason::OperationCompleted);
    }
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

float MaxScrollForActivePane(AppState& s, ui::PaneViewModel* out) {
    if (!s.pane || !s.pane->ActiveTab()) return 0.0f;
    ui::PaneViewModel pane;
    FillAppPaneViewModel(s, pane, *s.pane);
    s.home_catalog.Fill(pane, &s.places);
    // The pending projection has no row geometry to clamp against yet.
    const float max_scroll = pane.projection_loading ? std::max(pane.scroll_y, s.scrollTargetY)
        : s.renderer.MaxScrollForPane(pane, FocusedPaneRect(s));
    if (out) *out = std::move(pane);
    return max_scroll;
}

void ClampScroll(AppState& s) {
    app::Tab* tab = ActiveTab(s);
    if (!tab) return;
    ui::PaneViewModel pane;
    const float maxScroll = MaxScrollForActivePane(s, &pane);
    if (pane.projection_loading) return;
    tab->scroll_y = std::clamp(tab->scroll_y, 0.0f, maxScroll);
    s.scrollTargetY = std::clamp(s.scrollTargetY, 0.0f, maxScroll);
    const float maxScrollX = s.renderer.MaxScrollXForPane(pane, FocusedPaneRect(s));
    tab->scroll_x = std::clamp(tab->scroll_x, 0.0f, maxScrollX);
}

void EnsureRowVisible(AppState& s, app::Tab& tab, int index, bool animate) {
    if (index < 0) return;
    int viewRow = index;
    ui::PaneViewModel pane;
    const float maximum_y = MaxScrollForActivePane(s, &pane);
    const D2D1_RECT_F list = s.renderer.PaneListRect(pane, FocusedPaneRect(s));
    if (pane.filter_map || !pane.filter_text.empty()) {
        viewRow = pane.ViewIndex(index);
        if (viewRow < 0) return;
    }
    const D2D1_RECT_F item = s.renderer.ItemRectInPane(pane, FocusedPaneRect(s), viewRow);
    float target_y = tab.scroll_y, target_x = tab.scroll_x;
    if (item.top < list.top) target_y += item.top - list.top;
    else if (item.bottom > list.bottom) target_y += item.bottom - list.bottom;
    if (item.left < list.left) target_x += item.left - list.left;
    else if (item.right > list.right) target_x += item.right - list.right;
    const float maximum_x = s.renderer.MaxScrollXForPane(pane, FocusedPaneRect(s));
    target_y = std::clamp(target_y, 0.0f, maximum_y);
    target_x = std::clamp(target_x, 0.0f, maximum_x);
    if (animate && s.renderer.MotionEnabled() && !s.shot_high_contrast) {
        if (s.scrollAnimating && s.keyboardScroll &&
            std::abs(target_y - s.scrollTargetY) < 0.01f &&
            std::abs(target_x - s.keyboardScrollTargetX) < 0.01f) return;
        s.horizontalScrollMotion.Reset();
        CancelScrollAnimation(s);
        s.keyboardScroll = true;
        s.keyboardScrollFrom = {tab.scroll_x, tab.scroll_y};
        s.keyboardScrollTargetX = target_x;
        s.scrollTargetY = target_y;
        s.keyboardScrollElapsedMs = 0;
        s.scrollLastUpdateTime = std::chrono::steady_clock::now();
        s.scrollAnimating = std::abs(target_y - tab.scroll_y) > 0.01f ||
            std::abs(target_x - tab.scroll_x) > 0.01f;
        if (!s.scrollAnimating) s.keyboardScroll = false;
        if (s.scrollAnimating) MaybePrefetchSearchPage(s);
        return;
    }
    if (animate || s.keyboardScroll) CancelScrollAnimation(s);
    tab.scroll_y = target_y;
    tab.scroll_x = target_x;
    ClampScroll(s);
}

bool PointInList(const AppState& s, int mx, int my) {
    const D2D1_RECT_F list = ListRect(s);
    return mx >= list.left && mx < list.right && my >= list.top && my < list.bottom;
}

void ResetMarquee(AppState& s) {
    s.marqueePending = false;
    s.marqueeActive = false;
    s.marqueeAdditive = false;
    s.marqueeButton = 0;
    s.marqueeTabIdentity = s.marqueeViewGeneration = 0;
    s.marqueeBase.clear();
    s.blankClickPane = nullptr;
    s.blankClickTab = nullptr;
    s.blankClickGeneration = 0;
}

static void CancelMarquee(AppState& s) {
    if (s.marqueeButton == MK_RBUTTON) {
        s.rightMarqueeCancelled = true;
        s.context_menu.Close();
    }
    ResetMarquee(s);
}

static bool MatchesMarqueeTab(const AppState& s, const app::Tab* tab) {
    return tab && tab->network_identity == s.marqueeTabIdentity &&
        tab->view_generation == s.marqueeViewGeneration;
}

static void BeginMarquee(AppState& s, app::Tab* tab, POINT point, WPARAM button, bool additive) {
    s.marqueePending = true;
    s.marqueeActive = false;
    s.marqueeButton = button;
    s.marqueeAdditive = additive;
    s.marqueeStart = s.marqueeCur = point;
    s.marqueeTabIdentity = tab ? tab->network_identity : 0;
    s.marqueeViewGeneration = tab ? tab->view_generation : 0;
    s.marqueeBase.clear();
    if (tab && additive) {
        tab->MaterializeSelection();
        s.marqueeBase = tab->selected;
    }
    SetCapture(s.hwnd);
}

void ApplyMarqueeSelection(AppState& s) {
    app::Tab* tab = ActiveTab(s);
    if (!MatchesMarqueeTab(s, tab) || !tab->snapshot) return;
    const int n = static_cast<int>(tab->EntryCount());
    const D2D1_RECT_F list = ListRect(s);
    const float left = static_cast<float>(std::min(s.marqueeStart.x, s.marqueeCur.x));
    const float top = static_cast<float>(std::min(s.marqueeStart.y, s.marqueeCur.y));
    const float right = static_cast<float>(std::max(s.marqueeStart.x, s.marqueeCur.x));
    const float bottom = static_cast<float>(std::max(s.marqueeStart.y, s.marqueeCur.y));
    const float clipL = std::max(left, list.left);
    const float clipT = std::max(top, list.top);
    const float clipR = std::min(right, list.right);
    const float clipB = std::min(bottom, list.bottom);

    ++tab->selection_revision;
    tab->all_selected = false;
    tab->selected.clear();
    if (s.marqueeAdditive) tab->selected = s.marqueeBase;

    if (n > 0 && clipR > clipL && clipB > clipT) {
        ui::PaneViewModel pane;
        FillAppPaneViewModel(s, pane, *s.pane);
        const auto [first, last] = s.renderer.VisibleRangeInPane(pane, FocusedPaneRect(s));
        const D2D1_RECT_F marquee = D2D1::RectF(clipL, clipT, clipR, clipB);
        for (int view = first; view >= 0 && view <= last; ++view) {
            const D2D1_RECT_F item = s.renderer.ItemRectInPane(pane, FocusedPaneRect(s), view);
            if (item.bottom <= item.top || item.right <= marquee.left || item.left >= marquee.right ||
                item.bottom <= marquee.top || item.top >= marquee.bottom) continue;
            const int source = pane.SourceIndex(view);
            if (source >= 0) tab->selected.insert(source);
        }
    }

    if (tab->selected.empty()) {
        tab->selected_index = -1;
        return;
    }
    ui::PaneViewModel focusPane;
    FillAppPaneViewModel(s, focusPane, *s.pane);
    int focus = s.renderer.ItemFromPointInPane(focusPane, FocusedPaneRect(s),
                                               static_cast<float>(s.marqueeCur.x),
                                               static_cast<float>(s.marqueeCur.y));
    if (tab->selected.contains(focus)) tab->selected_index = focus;
    else tab->selected_index = *tab->selected.begin();
    if (tab->selection_anchor < 0) tab->selection_anchor = tab->selected_index;
    if (static_cast<int>(tab->selected.size()) == n) {
        tab->all_selected = true;
        tab->selected.clear();
    }
}

static void UpdateMarquee(AppState& s, POINT point) {
    s.marqueeCur = point;
    if (!s.marqueeActive &&
        (std::abs(point.x - s.marqueeStart.x) >= GetSystemMetrics(SM_CXDRAG) ||
         std::abs(point.y - s.marqueeStart.y) >= GetSystemMetrics(SM_CYDRAG))) {
        s.marqueeActive = true;
        s.marqueePending = false;
        if (s.marqueeButton == MK_RBUTTON) s.context_menu.Close();
    }
    if (s.marqueeActive) ApplyMarqueeSelection(s);
}

void HandleListRowClick(AppState& s, int index, bool ctrl, bool shift) {
    app::Tab* tab = ActiveTab(s);
    if (!tab) return;
    s.clickCollapseIndex = -1;
    s.clickToggleOnRelease = false;
    s.clickPane = s.pane;
    s.clickTabIdentity = tab->network_identity;
    s.clickViewGeneration = tab->view_generation;
    if (shift) {
        const int anchor = tab->selection_anchor >= 0 ? tab->selection_anchor
            : (tab->selected_index >= 0 ? tab->selected_index : index);
        tab->SelectRange(anchor, index);
    } else if (ctrl) {
        // A selected item remains part of the drag payload. Only a completed
        // Ctrl-click (without a drag) removes it from the selection.
        if (tab->IsSelected(index)) {
            tab->selected_index = index;
            s.clickCollapseIndex = index;
            s.clickToggleOnRelease = true;
        } else {
            tab->ToggleSelect(index);
        }
    } else if (tab->IsSelected(index) && tab->SelectedCount() > 1) {
        tab->selected_index = index;
        s.clickCollapseIndex = index;
    } else {
        tab->SelectOnly(index);
    }
}

bool ListRowClickMatches(const AppState& s) {
    const app::Tab* tab = s.pane ? s.pane->ActiveTab() : nullptr;
    return tab && s.pane == s.clickPane && tab->network_identity == s.clickTabIdentity &&
        tab->view_generation == s.clickViewGeneration;
}

void CancelPendingListRowClick(AppState& s) {
    s.clickCollapseIndex = -1;
    s.clickToggleOnRelease = false;
    s.clickPane = nullptr;
    s.clickTabIdentity = 0;
    s.clickViewGeneration = 0;
    s.dragPending = false;
}

void FinishListRowClick(AppState& s) {
    if (app::Tab* tab = ActiveTab(s); ListRowClickMatches(s) && s.clickCollapseIndex >= 0) {
        if (s.clickToggleOnRelease) tab->ToggleSelect(s.clickCollapseIndex);
        else tab->SelectOnly(s.clickCollapseIndex);
    }
    CancelPendingListRowClick(s);
}

// ---- Sidebar section header drag: reorders the sections ---------------------
// The order lives in AppState::sidebarOrder (logical ids); the masks stay keyed
// by id, so a reorder never shuffles what is hidden or folded.

// A press must travel this far before it becomes a reorder; below it the
// gesture stays a click (fold a section, open a row).
constexpr int kSidebarDragDeadzonePx = 4;

void ResetSidebarGroupDrag(AppState& s) {
    s.groupDragPending = false;
    s.groupDragActive = false;
    s.groupDragId = -1;
    s.groupDragToIndex = -1;
    s.groupGapVisible = false;
    s.groupGapLineY = 0.0f;
    s.groupDragPath.clear();
}

// ---- Quick-access row drag -------------------------------------------------

void ResetSidebarPinDrag(AppState& s) {
    s.pinDragPending = false;
    s.pinDragActive = false;
    s.pinDragPath.clear();
    s.pinDragRun = -1;
    s.pinDragToIndex = -1;
    s.pinGapVisible = false;
    s.pinGapLineY = 0.0f;
}

bool CancelSidebarReorder(AppState& s) {
    const bool pending = s.groupDragPending || s.groupDragActive ||
        s.pinDragPending || s.pinDragActive || s.starDragPending || s.starDragActive ||
        s.tagDragPending || s.tagDragActive;
    if (!pending) return false;
    ResetSidebarGroupDrag(s);
    ResetSidebarPinDrag(s);
    s.starDragPending = false;
    s.starDragActive = false;
    s.starDragPath.clear();
    s.dropSidebar = -1;
    if (s.tagDragPending || s.tagDragActive) {
        s.tagDragPending = false;
        s.tagDragActive = false;
        s.tagDragTag = -1;
        s.tagDragPath.clear();
        s.tagOrder.clear();
        s.tagGapVisible = false;
        s.tagGapFrom = s.tagGapTo = s.tagGapLineY = 0.0f;
        s.tagTracks.clear();
        s.tagOffsets.clear();
    }
    if (GetCapture() == s.hwnd) ReleaseCapture();
    InvalidateRect(s.hwnd, nullptr, FALSE);
    return true;
}

void QueueDetailsAttributeToggle(AppState& s, const std::wstring& path, DWORD flag) {
    const auto* tab = ActiveTab(s);
    if (!tab || !s.pane || !s.details_attribute_mailbox) return;
    app::DetailsAttributeResult result;
    result.pane = s.pane;
    result.pane_lifetime = s.pane->lifetime_token;
    result.tab_identity = tab->network_identity;
    result.view_generation = tab->view_generation;
    result.path = path;
    const auto mailbox = s.details_attribute_mailbox;
    ++s.details_attribute_pending[path];
    if (s.worker.EnqueueIo([mailbox, result = std::move(result), flag]() mutable {
            result.error = app::ToggleDetailsAttribute(result.path, flag);
            mailbox->Publish(std::move(result));
        })) return;
    if (--s.details_attribute_pending[path] == 0) s.details_attribute_pending.erase(path);
    s.notification_toast.ShowError(s.hwnd, l10n::Get(l10n::StringId::DetailsAttributes),
        format::FileOperationErrorText(HRESULT_FROM_WIN32(ERROR_NOT_ENOUGH_QUOTA)));
}

void ReceiveDetailsAttributeResult(AppState& s, WPARAM identity) {
    if (!s.details_attribute_mailbox) return;
    for (auto& result : s.details_attribute_mailbox->Take(identity)) {
        bool finished = true;
        if (const auto pending = s.details_attribute_pending.find(result.path);
            pending != s.details_attribute_pending.end()) {
            finished = --pending->second == 0;
            if (finished) s.details_attribute_pending.erase(pending);
        }
        if (result.error != ERROR_SUCCESS) {
            s.notification_toast.ShowError(s.hwnd, l10n::Get(l10n::StringId::DetailsAttributes),
                result.path + L"\n" + format::FileOperationErrorText(HRESULT_FROM_WIN32(result.error)));
        }
        const auto lifetime = result.pane_lifetime.lock();
        const auto* tab = ActiveTab(s);
        if (finished && lifetime && s.pane == result.pane &&
            s.pane->lifetime_token == lifetime && tab &&
            tab->network_identity == result.tab_identity &&
            tab->view_generation == result.view_generation &&
            BuildVm(s, false).details.path == result.path)
            RefreshActiveTab(s, RefreshReason::FileChange);
    }
}

// Insertion slot for any row, measured against all visible quick-access rows.
void UpdateSidebarPinDrag(AppState& s, int my) {
    if (!s.pinDragActive || s.pinDragPath.empty()) return;
    ui::WindowViewModel vm = BuildVm(s, false);
    const float w = static_cast<float>(s.compositor.Width());
    const float h = static_cast<float>(s.compositor.Height());
    const int section = static_cast<int>(app::SidebarSectionId::QuickAccess);

    std::vector<D2D1_RECT_F> rows;
    const int group = app::SidebarSectionIndex(vm, section);
    if (group >= 0) {
        const auto& items = vm.sidebar[static_cast<size_t>(group)].items;
        for (int i = 0; i < static_cast<int>(items.size()); ++i) {
            D2D1_RECT_F rc{};
            if (s.renderer.SidebarRowRect(vm, w, h, section, i, &rc)) rows.push_back(rc);
        }
    }

    const float cursor = static_cast<float>(my);
    int insert_at = static_cast<int>(rows.size());
    float line_y = rows.empty() ? 0.0f : rows.back().bottom;
    for (size_t i = 0; i < rows.size(); ++i) {
        if (cursor < (rows[i].top + rows[i].bottom) * 0.5f) {
            insert_at = static_cast<int>(i);
            line_y = rows[i].top;
            break;
        }
    }
    s.pinDragToIndex = insert_at;
    s.pinGapLineY = line_y;
    s.pinGapVisible = line_y > 0.0f;
}

// Insertion slot under the cursor plus the indicator line for it. Sections the
// bands do not cover (hidden, or scrolled past) keep their order.
void UpdateSidebarGroupDrag(AppState& s, int my) {
    if (!s.groupDragActive || s.groupDragId < 0) return;
    ui::WindowViewModel vm = BuildVm(s, false);
    std::vector<ui::SidebarGroupBand> bands;
    s.renderer.SidebarGroupBands(vm, static_cast<float>(s.compositor.Width()),
                                 static_cast<float>(s.compositor.Height()), bands);

    std::vector<int> rest;
    rest.reserve(s.sidebarOrder.size());
    for (int id : s.sidebarOrder)
        if (id != s.groupDragId) rest.push_back(id);

    const float cursor = static_cast<float>(my);
    int insert_at = static_cast<int>(rest.size());
    float line_y = 0.0f;
    for (const auto& band : bands) {
        if (band.group < 0 || band.group >= static_cast<int>(vm.sidebar.size())) continue;
        const int id = vm.sidebar[static_cast<size_t>(band.group)].id;
        if (id == s.groupDragId) continue;
        const auto it = std::find(rest.begin(), rest.end(), id);
        if (it == rest.end()) continue;
        if (cursor < (band.top + band.bottom) * 0.5f) {
            insert_at = static_cast<int>(it - rest.begin());
            line_y = band.top;
            break;
        }
    }
    if (line_y <= 0.0f && !bands.empty()) line_y = bands.back().bottom;
    s.groupDragToIndex = insert_at;
    s.groupGapLineY = line_y;
    s.groupGapVisible = line_y > 0.0f;
}

void CommitSidebarGroupDrag(AppState& s) {
    if (!s.groupDragActive || s.groupDragId < 0) return;
    std::vector<int> rest;
    rest.reserve(s.sidebarOrder.size());
    for (int id : s.sidebarOrder)
        if (id != s.groupDragId) rest.push_back(id);
    if (s.groupDragToIndex < 0 || s.groupDragToIndex > static_cast<int>(rest.size()))
        s.groupDragToIndex = static_cast<int>(rest.size());
    rest.insert(rest.begin() + s.groupDragToIndex, s.groupDragId);
    s.sidebarOrder = app::NormalizeSidebarOrder(rest);
}

void CancelRenameClick(AppState& s) {
    s.renameClickCandidate = false;
    s.renameClickPane = nullptr;
    s.renameClickTab = nullptr;
    s.renameClickIndex = -1;
    s.renameClickDue = 0;
    s.renameClickStarted = 0;
    s.renameClickPath.clear();
}

bool PointInHitItemName(AppState& s, const ui::WindowViewModel& vm,
                               const ui::HitTestResult& hit, float x, float y) {
    if (hit.region != ui::HitTestResult::Row || hit.index < 0) return false;
    if (hit.pane_index >= 0 &&
        hit.pane_index < static_cast<int>(vm.pane_slots.size())) {
        const auto& slot = vm.pane_slots[static_cast<size_t>(hit.pane_index)];
        return s.renderer.PointInItemName(slot.pane, slot.rect, hit.index, x, y);
    }
    return s.renderer.PointInItemName(vm.pane, FocusedPaneRect(s), hit.index, x, y);
}

void CancelScrollAnimation(AppState& s) {
    s.scrollAnimating = false;
    s.scrollVelocityY = 0.0f;
    s.keyboardScroll = false;
}

void UpdateSmoothScroll(AppState& s);

static float SmoothScrollMaximum(AppState& s) {
    if (!IsSettingsTab(ActiveTab(s))) return MaxScrollForActivePane(s);
    return s.renderer.SettingsMaxScroll(BuildVm(s, false),
        static_cast<float>(s.compositor.Width()), static_cast<float>(s.compositor.Height()));
}

static void SetSmoothScrollOffset(AppState& s, app::Tab& tab, float value, float maximum) {
    if (IsSettingsTab(&tab)) s.settings.SetScroll(value, maximum);
    else tab.scroll_y = value;
}

void StartSmoothScroll(AppState& s, float delta) {
    app::Tab* tab = ActiveTab(s);
    if (!tab) return;
    if (s.scrollAnimating) UpdateSmoothScroll(s);
    if (s.keyboardScroll) CancelScrollAnimation(s);
    const bool settings = IsSettingsTab(tab);
    const float maxScroll = SmoothScrollMaximum(s);
    const float offset = std::clamp(settings ? s.settings.scroll() : tab->scroll_y, 0.0f, maxScroll);
    SetSmoothScrollOffset(s, *tab, offset, maxScroll);
    if (!s.renderer.MotionEnabled() || s.shot_high_contrast) {
        CancelScrollAnimation(s);
        SetSmoothScrollOffset(s, *tab, std::clamp(offset + delta, 0.0f, maxScroll), maxScroll);
        s.scrollTargetY = settings ? s.settings.scroll() : tab->scroll_y;
        return;
    }
    if (!s.scrollAnimating) {
        s.scrollVelocityY = 0.0f;
        s.scrollLastUpdateTime = std::chrono::steady_clock::now();
    }
    // Each wheel event adds momentum. Reversing direction should respond to
    // the new gesture immediately instead of first coasting the old way.
    if (s.scrollVelocityY * delta < 0.0f) s.scrollVelocityY = 0.0f;
    const D2D1_RECT_F list = settings
        ? s.renderer.ContentRect(static_cast<float>(s.compositor.Width()),
            static_cast<float>(s.compositor.Height())) : ListRect(s);
    const float max_travel = std::max(1.0f, (list.bottom - list.top) * 1.5f);
    const float response_ms = static_cast<float>(AppState::kScrollResponseMs);
    s.scrollVelocityY = std::clamp(s.scrollVelocityY + delta / response_ms,
        -max_travel / response_ms, max_travel / response_ms);
    s.scrollTargetY = std::clamp(offset + s.scrollVelocityY * response_ms,
                                  0.0f, maxScroll);
    s.scrollAnimating = std::abs(s.scrollTargetY - offset) > 0.01f;
    if (!s.scrollAnimating) s.scrollVelocityY = 0.0f;
    if (!settings) MaybePrefetchSearchPage(s);
}

void UpdateSmoothScroll(AppState& s) {
    if (!s.scrollAnimating) return;
    app::Tab* tab = ActiveTab(s);
    if (!tab) { CancelScrollAnimation(s); return; }
    auto now = std::chrono::steady_clock::now();
    const double elapsed = std::max(0.0,
        std::chrono::duration<double, std::milli>(now - s.scrollLastUpdateTime).count());
    s.scrollLastUpdateTime = now;

    const float maxScroll = SmoothScrollMaximum(s);
    float offset = std::clamp(IsSettingsTab(tab) ? s.settings.scroll() : tab->scroll_y,
        0.0f, maxScroll);
    s.scrollTargetY = std::clamp(s.scrollTargetY, 0.0f, maxScroll);
    if (s.keyboardScroll) {
        s.keyboardScrollElapsedMs += static_cast<float>(elapsed);
        const float progress = !s.renderer.MotionEnabled() || s.shot_high_contrast ? 1.0f :
            ui::fluent::EvaluateMotion({100.0f, ui::fluent::EasingCurve::OutCubic}, s.keyboardScrollElapsedMs);
        ui::PaneViewModel pane;
        FillAppPaneViewModel(s, pane, *s.pane);
        const float maximum_x = pane.projection_loading ? std::max(tab->scroll_x, s.keyboardScrollTargetX)
            : s.renderer.MaxScrollXForPane(pane, FocusedPaneRect(s));
        s.keyboardScrollTargetX = std::clamp(s.keyboardScrollTargetX, 0.0f, maximum_x);
        tab->scroll_y = std::clamp(s.keyboardScrollFrom.y + (s.scrollTargetY - s.keyboardScrollFrom.y) * progress,
            0.0f, maxScroll);
        tab->scroll_x = std::clamp(s.keyboardScrollFrom.x + (s.keyboardScrollTargetX - s.keyboardScrollFrom.x) * progress,
            0.0f, maximum_x);
        if (progress >= 1.0f) CancelScrollAnimation(s);
        return;
    }
    const float decay = s.renderer.MotionEnabled() && !s.shot_high_contrast
        ? static_cast<float>(std::exp(-elapsed / AppState::kScrollResponseMs)) : 0.0f;
    const float travel = s.scrollVelocityY *
        static_cast<float>(AppState::kScrollResponseMs) * (1.0f - decay);
    const float next = std::clamp(offset + travel, 0.0f, maxScroll);
    const bool hit_edge = next != offset + travel;
    offset = next;
    s.scrollVelocityY *= decay;
    if (hit_edge || std::abs(s.scrollVelocityY *
            static_cast<float>(AppState::kScrollResponseMs)) <= 0.5f) {
        offset = std::clamp(offset + s.scrollVelocityY *
            static_cast<float>(AppState::kScrollResponseMs), 0.0f, maxScroll);
        CancelScrollAnimation(s);
    }
    SetSmoothScrollOffset(s, *tab, offset, maxScroll);
    s.scrollTargetY = std::clamp(offset + s.scrollVelocityY *
        static_cast<float>(AppState::kScrollResponseMs), 0.0f, maxScroll);
}

void StartSidebarFold(AppState& s, int section) {
    if (section < 0 || section >= app::kSidebarSectionCount) return;
    if (!s.renderer.MotionEnabled() || s.shot_high_contrast) {
        s.sidebarFoldTracks.erase(section);
        return;
    }
    const ULONGLONG now = app::PaneAnimationTimeMs();
    const float target = (s.sidebarCollapsedMask & (1u << section)) ? 0.0f : 1.0f;
    float current = 1.0f - target;
    if (const auto it = s.sidebarFoldTracks.find(section); it != s.sidebarFoldTracks.end()) {
        const float t = std::clamp(static_cast<float>(now - it->second.started) / 180.0f, 0.0f, 1.0f);
        const float eased = t * t * (3.0f - 2.0f * t);
        current = it->second.from + (it->second.to - it->second.from) * eased;
    }
    s.sidebarFoldTracks[section] = {current, target, now};
}

bool TickSidebarFolds(AppState& s, ULONGLONG now) {
    const bool active = !s.sidebarFoldTracks.empty();
    for (auto it = s.sidebarFoldTracks.begin(); it != s.sidebarFoldTracks.end();) {
        if (now - it->second.started >= 180) it = s.sidebarFoldTracks.erase(it);
        else ++it;
    }
    return active;
}

LRESULT HandleMouseMove(AppState* s, HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        if (!s) return DefWindowProcW(hwnd, msg, wParam, lParam);
        int mx = GET_X_LPARAM(lParam);
        int my = GET_Y_LPARAM(lParam);
        s->hoverPoint = POINT{ mx, my };
        if (SysCtxPreviewDragMove(*s, mx, my, wParam) ||
            PulseMenuPreviewDragMove(*s, mx, my, wParam)) return 0;

        // Press-and-hold on the top staging-tray card: the card follows the
        // pointer; releasing decides between a fling to the back and a spring.
        if (s->trayDrag.pending || s->trayDrag.active) {
            if ((GetKeyState(VK_LBUTTON) & 0x8000) == 0) {
                ReleaseTrayDrag(*s, false);
                if (GetCapture() == hwnd) ReleaseCapture();
                return 0;
            }
            const float sc = std::max(0.5f, s->scale);
            const float dx = static_cast<float>(mx - s->trayDrag.x0) / sc;
            const float dy = static_cast<float>(my - s->trayDrag.y0) / sc;
            if (!s->trayDrag.active && std::abs(dx) + std::abs(dy) > 3.0f)
                s->trayDrag.active = true;
            const double now = TrayAnimationNow();
            const float dt = static_cast<float>(std::max(1.0, now - s->trayDrag.last_t));
            const float inst = static_cast<float>(mx - s->trayDrag.last_x) / sc / dt;
            s->trayDrag.vx = s->trayDrag.vx * 0.4f + inst * 0.6f;
            s->trayDrag.last_x = mx;
            s->trayDrag.last_t = now;
            s->trayDrag.dx = dx;
            s->trayDrag.dy = dy;
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }

        if (s->stripResizing || s->stripHScrolling) {
            if ((GetKeyState(VK_LBUTTON) & 0x8000) == 0) {
                EndColumnStripResize(*s);
                if (GetCapture() == hwnd) ReleaseCapture();
            } else {
                UpdateColumnStripResize(*s, mx);
            }
            return 0;
        }

        if (s->columnResizing) {
            if ((GetKeyState(VK_LBUTTON) & 0x8000) == 0) {
                SaveResizedColumns(*s);
                s->columnResizing = false;
                s->columnResizeIndex = -1;
                s->columnResizePane = -1;
                if (GetCapture() == hwnd) ReleaseCapture();
            } else {
                ui::WindowViewModel resizeVm = BuildVm(*s);
                D2D1_RECT_F paneRect = s->renderer.ContentRect(
                    static_cast<float>(s->compositor.Width()),
                    static_cast<float>(s->compositor.Height()));
                if (s->columnResizePane >= 0 &&
                    s->columnResizePane < static_cast<int>(resizeVm.pane_slots.size())) {
                    const auto& resizeSlot = resizeVm.pane_slots[
                        static_cast<size_t>(s->columnResizePane)];
                    paneRect = s->renderer.PaneBodyBounds(resizeSlot.pane, resizeSlot.rect);
                } else {
                    paneRect = s->renderer.PaneBodyBounds(resizeVm.pane, paneRect);
                }
                app::Pane* resizePane = PaneAtSlot(*s, s->columnResizePane);
                app::Tab* resizeTab = resizePane ? resizePane->ActiveTab() : nullptr;
                if (resizeTab) {
                    const auto& paneVm = s->columnResizePane >= 0 &&
                        s->columnResizePane < static_cast<int>(resizeVm.pane_slots.size())
                        ? resizeVm.pane_slots[static_cast<size_t>(s->columnResizePane)].pane : resizeVm.pane;
                    const auto columns = s->renderer.DetailsColumns(paneRect, paneVm);
                    const float cursor = s->columnResizeIndex == columns.count - 1
                        ? columns.right + static_cast<float>(mx) - s->columnResizeLastX
                        : static_cast<float>(mx);
                    s->columnResizeLastX = static_cast<float>(mx);
                    if (resizeTab->details_columns.configured && !paneVm.HasPathColumn()) {
                        auto configured = paneVm;
                        s->renderer.ResizeConfiguredColumn(paneRect, configured, s->columnResizeIndex, cursor);
                        resizeTab->details_columns = std::move(configured.details_columns);
                    } else if (paneVm.HasPathColumn()) {
                        resizeTab->PathColumnDividers() =
                            s->renderer.ResizeSearchColumnDivider(
                                paneRect, resizeTab->PathColumnDividers(),
                                s->columnResizeIndex, cursor, paneVm.ShowStatusColumn());
                    } else {
                        resizeTab->details_column_dividers =
                            s->renderer.ResizeDetailsColumnDivider(
                                paneRect, resizeTab->details_column_dividers,
                                s->columnResizeIndex, cursor, paneVm.ShowStatusColumn());
                    }
                }
                s->hoverRegion = static_cast<int>(ui::HitTestResult::ColumnDivider);
                s->hoverControlIndex = s->columnResizeIndex;
                s->hoverPaneIndex = s->columnResizePane;
                if (s->renameIndex >= 0) LayoutRenameOverlay(*s);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }

        if (s->detailsPanelResizing) {
            if ((wParam & MK_LBUTTON) == 0) {
                EndDetailsPanelResize(*s);
                InvalidateRect(hwnd, nullptr, FALSE);
                if (GetCapture() == hwnd) ReleaseCapture();
            } else {
                const float width = (static_cast<float>(s->compositor.Width())
                    - s->renderer.Margin() - static_cast<float>(mx)) / s->scale;
                // Explorer-style limit: the window decides how far the splitter goes.
                const float max_width = s->renderer.DetailsMaxWidthDip(
                    static_cast<float>(s->compositor.Width()));
                if (s->terminalPanelResizing) {
                    const int terminal_width = static_cast<int>(std::lround(std::clamp(
                        width, ui::kDetailsMinWidthDip, (std::min)(max_width, ui::kPanelWidthMaxDip))));
                    s->core.terminal_panel_resize_width = terminal_width;
                    s->core.windows.ForEach([&](HWND window, AppState& state) {
                        state.renderer.SetTerminalPanelWidth(static_cast<float>(terminal_width));
                        if (&state != s && state.showTerminalPanel) InvalidateRect(window, nullptr, FALSE);
                    });
                } else {
                    s->detailsPanelWidth = std::clamp(width, ui::kDetailsMinWidthDip, max_width);
                    s->renderer.SetDetailsPanelWidth(s->detailsPanelWidth);
                }
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }

        if (s->splitterDragging) {
            if (UpdateSplitterDrag(*s, mx, my)) {
                if (!s->splitterDragging && GetCapture() == hwnd) ReleaseCapture();
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
        }

        if (s->scrollbarDragging) {
            app::Tab* tab = ActiveTab(*s);
            if (!tab || (GetKeyState(VK_LBUTTON) & 0x8000) == 0) {
                s->scrollbarDragging = false;
                s->scrollbarHorizontal = false;
                s->scrollbarSidebar = false;
                if (GetCapture() == hwnd) ReleaseCapture();
            } else {
                ui::WindowViewModel dragVm = BuildVm(*s);
                D2D1_RECT_F track{}, thumb{};
                float maxScroll = 0.0f;
                if (s->scrollbarSidebar && s->renderer.SidebarScrollbarGeometry(
                        dragVm, static_cast<float>(s->compositor.Width()),
                        static_cast<float>(s->compositor.Height()), track, thumb, maxScroll)) {
                    const float travel = std::max(1.0f,
                        (track.bottom - track.top) - (thumb.bottom - thumb.top));
                    s->sidebarScroll = std::clamp(s->scrollbarDragStartScroll +
                        (my - s->scrollbarDragStartY) * maxScroll / travel, 0.0f, maxScroll);
                    InvalidateRect(hwnd, nullptr, FALSE);
                } else if (!s->scrollbarSidebar && s->scrollbarHorizontal &&
                    HorizontalScrollbarGeometry(*s, dragVm.pane, track, thumb, maxScroll)) {
                    const float travel = std::max(1.0f,
                        (track.right - track.left) - (thumb.right - thumb.left));
                    tab->scroll_x = std::clamp(s->scrollbarDragStartScroll +
                        (mx - s->scrollbarDragStartX) * maxScroll / travel, 0.0f, maxScroll);
                    InvalidateRect(hwnd, nullptr, FALSE);
                } else if (!s->scrollbarSidebar && !s->scrollbarHorizontal &&
                           (dragVm.settings_open
                            ? s->renderer.SettingsScrollbarGeometry(dragVm,
                                static_cast<float>(s->compositor.Width()),
                                static_cast<float>(s->compositor.Height()), track, thumb, maxScroll)
                            : ScrollbarGeometry(*s, dragVm.pane, track, thumb, maxScroll))) {
                    const float travel = std::max(1.0f,
                        (track.bottom - track.top) - (thumb.bottom - thumb.top));
                    const float value = std::clamp(
                        (my - track.top - std::min(s->scrollbarGrabOffset, thumb.bottom - thumb.top))
                            * maxScroll / travel,
                        0.0f, maxScroll);
                    SetSmoothScrollOffset(*s, *tab, value, maxScroll);
                    s->scrollTargetY = value;
                    if (!dragVm.settings_open) MaybePrefetchSearchPage(*s);
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                return 0;
            }
        }

        if (s->paneDragPending || s->paneDragging) {
            if ((GetKeyState(VK_LBUTTON) & 0x8000) == 0) {
                s->paneDragPending = false;
                s->paneDragging = false;
                s->paneDragLayoutIndex = s->paneDragPaneIndex = -1;
                if (GetCapture() == hwnd) ReleaseCapture();
            } else {
                if (!s->paneDragging && s->paneDragPaneIndex >= 0 &&
                    std::abs(mx - s->paneDragStartPt.x) +
                    std::abs(my - s->paneDragStartPt.y) >= GetSystemMetrics(SM_CXDRAG))
                    s->paneDragging = true;
                if (s->paneDragging) {
                    SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
                    InvalidateRect(hwnd, nullptr, FALSE);
                    return 0;
                }
            }
        }

        if (s->tabDragPending) {
            if ((GetKeyState(VK_LBUTTON) & 0x8000) == 0) {
                s->tabDragPending = false;
                s->tabDragging = false;
                s->tabDragIndex = -1;
                s->tabDragRunPos = 0;
                s->tabDragRunLen = 1;
                s->tabDragFromChip = false;
                s->tabDragGroupId = 0;
                s->tabDragSlots = 1.0f;
                s->tabOrder.clear();
                if (GetCapture() == hwnd) ReleaseCapture();
            } else if (s->tabDragging ||
                       (s->pane && !s->window_tabs.items.empty() &&
                        (std::abs(mx - s->tabDragStartPt.x) >= 2 ||
                         std::abs(my - s->tabDragStartPt.y) >= GetSystemMetrics(SM_CYDRAG)))) {
                if (!s->tabDragging && s->pane &&
                    s->tabDragIndex >= 0 &&
                    s->tabDragIndex < static_cast<int>(s->window_tabs.items.size())) {
                    ui::WindowViewModel vm0 = BuildVm(*s);
                    const float w0 = static_cast<float>(s->compositor.Width());
                    const int n0 = static_cast<int>(vm0.tabs.size());
                    D2D1_RECT_F first{}, last{}, self{};
                    bool haveEnds = false;
                    for (int i = 0; i < n0; ++i) {
                        D2D1_RECT_F rc{};
                        if (!s->renderer.TabItemRect(vm0, w0, i, &rc)) continue; // hidden
                        if (!haveEnds) first = rc;
                        last = rc;
                        haveEnds = true;
                    }
                    bool selfOk = s->renderer.TabItemRect(vm0, w0, s->tabDragIndex, &self);
                    bool chipBlock = false;
                    if (!selfOk && s->tabDragFromChip) {
                        // Collapsed group: the chip itself is the drag block.
                        for (int gi = 0; gi < static_cast<int>(vm0.tab_groups.size()); ++gi) {
                            if (vm0.tab_groups[static_cast<size_t>(gi)].id == s->tabDragGroupId &&
                                s->renderer.TabGroupChipRect(vm0, w0, gi, &self)) {
                                selfOk = true;
                                chipBlock = true;
                                break;
                            }
                        }
                    }
                    if (n0 >= 1 && n0 == static_cast<int>(s->window_tabs.items.size()) &&
                        haveEnds && selfOk) {
                        s->tabDragging = true;
                        s->tabFlowLeft = first.left;
                        s->tabFlowRight = last.right;
                        s->tabSlotW = self.right - self.left;
                        // Chrome ConstrainMoveIndex: pinned and unpinned tabs
                        // each stay within their own region while dragging.
                        {
                            const bool dragPinned = s->tabDragFromChip
                                ? false // groups never contain pinned tabs
                                : s->window_tabs.items[static_cast<size_t>(s->tabDragIndex)]->pinned;
                            int firstUnpinned = -1;
                            for (int i = 0; i < n0; ++i)
                                if (!s->window_tabs.items[static_cast<size_t>(i)]->pinned) {
                                    firstUnpinned = i;
                                    break;
                                }
                            if (firstUnpinned > 0) {
                                D2D1_RECT_F b{};
                                if (s->renderer.TabItemRect(vm0, w0, firstUnpinned, &b)) {
                                    if (dragPinned) s->tabFlowRight = b.left;
                                    else s->tabFlowLeft = b.left;
                                }
                            }
                        }
                        // Uniform pitch excludes group-chip offsets; rest
                        // rects come from TabItemRect where chips matter.
                        s->tabPitch = s->renderer.TabPitchPx(vm0, w0);
                        s->tabDragPressLeft = self.left;
                        s->tabDragFloatLeft = std::clamp(
                            self.left + static_cast<float>(mx - s->tabDragStartPt.x),
                            first.left, last.left);
                        s->tabDragLastX = mx;
                        s->tabTracks.clear();
                        s->tabOffsets.clear();
                        s->chipTracks.clear();
                        s->chipOffsets.clear();
                        s->tabOrder.resize(static_cast<size_t>(n0));
                        for (int i = 0; i < n0; ++i) s->tabOrder[static_cast<size_t>(i)] = i;
                        // Whole-group drags start from the chip; member tabs
                        // always drag solo (Chromium semantics).
                        s->tabDragRunPos = s->tabDragIndex;
                        s->tabDragRunLen = 1;
                        s->tabDragSlots = 1.0f;
                        s->tabDragBlockW = 0.0f;
                        if (s->tabDragFromChip) {
                            const int dragGroup =
                                s->window_tabs.items[static_cast<size_t>(s->tabDragIndex)]->tab_group;
                            int pos = s->tabDragIndex;
                            while (pos > 0 &&
                                   s->window_tabs.items[static_cast<size_t>(pos - 1)]->tab_group == dragGroup)
                                --pos;
                            int end = s->tabDragIndex;
                            while (end + 1 < n0 &&
                                   s->window_tabs.items[static_cast<size_t>(end + 1)]->tab_group == dragGroup)
                                ++end;
                            s->tabDragRunPos = pos;
                            s->tabDragRunLen = end - pos + 1;
                            if (chipBlock) {
                                s->tabDragSlots = s->tabPitch > 0.0f
                                    ? (self.right - self.left) / s->tabPitch : 1.0f;
                                // Collapsed group: the chip alone is the drag
                                // block; its width is px, not slots.
                                s->tabDragBlockW = app::CollapsedChipBlockW(
                                    self.right - self.left, 4.0f * s->scale);
                            } else {
                                s->tabDragSlots = static_cast<float>(s->tabDragRunLen);
                                if (s->tabDragRunLen > 1) {
                                    D2D1_RECT_F runRc{};
                                    if (s->renderer.TabItemRect(vm0, w0, pos, &runRc))
                                        s->tabDragPressLeft = runRc.left;
                                }
                            }
                        }
                    } else {
                        s->tabDragPending = false; // geometry unavailable: plain click
                    }
                }
                if (s->tabDragging) {
                    const int dx = mx - s->tabDragLastX;
                    // Collapsed chip drags clamp by the px block width; slot
                    // math only holds for tab-sized blocks.
                    const float dragBlockW = s->tabDragBlockW > 0.0f
                        ? s->tabDragBlockW : s->tabSlotW * s->tabDragSlots;
                    s->tabDragFloatLeft = std::clamp(
                        s->tabDragPressLeft + static_cast<float>(mx - s->tabDragStartPt.x),
                        s->tabFlowLeft,
                        std::max(s->tabFlowLeft, s->tabFlowRight - dragBlockW));
                    if (std::abs(dx) >= 2 && s->tabDragFromChip) {
                        // Whole-group drag: rotate the run as a block when its
                        // leading/trailing edge crosses the neighbor's center.
                        s->tabDragLastX = mx;
                        const int n = static_cast<int>(s->tabOrder.size());
                        const int runPos = s->tabDragRunPos;
                        const int runLen = s->tabDragRunLen;
                        int blockShift = 0; // -1 left, +1 right, 0 none
                        int siblingPos = -1;
                        if (dx < 0 && runPos > 0) siblingPos = runPos - 1;
                        else if (dx > 0 && runPos + runLen < n) siblingPos = runPos + runLen;
                        if (siblingPos >= 0 && s->tabDragBlockW > 0.0f) {
                            // Collapsed group: the chip alone is the drag
                            // block, so all geometry here is px-based (chips
                            // don't occupy whole slots).
                            const int adjIdx = s->tabOrder[static_cast<size_t>(siblingPos)];
                            const app::LayoutTab* adjTab =
                                (adjIdx >= 0 && adjIdx < static_cast<int>(s->window_tabs.items.size()))
                                    ? s->window_tabs.items[static_cast<size_t>(adjIdx)].get() : nullptr;
                            ui::WindowViewModel vmNow = BuildVm(*s);
                            const float ww = static_cast<float>(s->compositor.Width());
                            float adjRest = 0.0f; // neighbor rest left (px)
                            float adjCur = 0.0f;  // neighbor slide offset (px)
                            float adjW = 0.0f;    // neighbor visual width (px)
                            int adjChipGi = -1;   // vm.tab_groups index when the
                                                  // neighbor is another chip
                            int adjChipGid = 0;   // app::TabGroup::id of it
                            D2D1_RECT_F adjRc{};
                            if (s->renderer.TabItemRect(vmNow, ww, siblingPos, &adjRc)) {
                                adjRest = adjRc.left;
                                adjW = adjRc.right - adjRc.left;
                                if (adjTab) {
                                    const auto oit = s->tabOffsets.find(adjTab);
                                    if (oit != s->tabOffsets.end())
                                        adjCur = oit->second * s->tabPitch;
                                }
                            } else if (adjTab && adjTab->tab_group != 0) {
                                // Hidden member of another collapsed group:
                                // measure and animate that group's chip.
                                for (int gi = 0;
                                     gi < static_cast<int>(vmNow.tab_groups.size()); ++gi) {
                                    if (vmNow.tab_groups[static_cast<size_t>(gi)].id
                                            != adjTab->tab_group)
                                        continue;
                                    D2D1_RECT_F chipRc{};
                                    if (s->renderer.TabGroupChipRect(vmNow, ww, gi, &chipRc)) {
                                        adjChipGi = gi;
                                        adjChipGid = adjTab->tab_group;
                                        adjRest = chipRc.left;
                                        adjW = chipRc.right - chipRc.left;
                                        const auto oit = s->chipOffsets.find(adjChipGid);
                                        if (oit != s->chipOffsets.end()) adjCur = oit->second;
                                    }
                                    break;
                                }
                            }
                            if (adjTab && adjW > 0.0f) {
                                const float adjCenter = adjRest + adjCur + adjW * 0.5f;
                                if (app::ChipBlockCrossed(s->tabDragFloatLeft,
                                        s->tabDragBlockW, adjCenter, dx))
                                    blockShift = dx < 0 ? -1 : 1;
                            }
                            if (blockShift != 0 && adjTab) {
                                s->tabDragRunPos = app::MoveTabRun(
                                    s->tabOrder, runPos, runLen, blockShift);
                                // Measure the displaced unit's NEW rest with
                                // the post-move order; the track covers the
                                // difference from where it visibly sits now.
                                ui::WindowViewModel vmAfter = BuildVm(*s);
                                float newRest = 0.0f;
                                bool haveNew = false;
                                D2D1_RECT_F newRc{};
                                if (adjChipGi >= 0) {
                                    // Group index is stable: pane.tab_groups
                                    // order does not change with tab order.
                                    haveNew = s->renderer.TabGroupChipRect(
                                        vmAfter, ww, adjChipGi, &newRc);
                                } else {
                                    haveNew = s->renderer.TabItemRect(vmAfter, ww,
                                        siblingPos - blockShift * runLen, &newRc);
                                }
                                if (haveNew) newRest = newRc.left;
                                if (haveNew) {
                                    const float startPx = app::DisplacedRestDelta(
                                        adjRest, adjCur, newRest);
                                    if (adjChipGi >= 0) {
                                        if (std::abs(startPx) >= 1.0f) {
                                            s->chipTracks[adjChipGid] = AppState::TabTrack{
                                                startPx, 150, std::chrono::steady_clock::now() };
                                            s->chipOffsets[adjChipGid] = startPx;
                                        }
                                    } else if (s->tabPitch > 0.0f) {
                                        const float start = startPx / s->tabPitch;
                                        if (std::abs(start) >= 0.01f) {
                                            s->tabTracks[adjTab] = AppState::TabTrack{
                                                start, 150, std::chrono::steady_clock::now() };
                                            s->tabOffsets[adjTab] = start;
                                        }
                                    }
                                }
                            }
                        } else if (siblingPos >= 0) {
                            const int adjIdx = s->tabOrder[static_cast<size_t>(siblingPos)];
                            const app::LayoutTab* adjTab =
                                (adjIdx >= 0 && adjIdx < static_cast<int>(s->window_tabs.items.size()))
                                    ? s->window_tabs.items[static_cast<size_t>(adjIdx)].get() : nullptr;
                            const float adjOff = [&]() {
                                if (!adjTab) return 0.0f;
                                const auto oit = s->tabOffsets.find(adjTab);
                                return oit != s->tabOffsets.end() ? oit->second : 0.0f;
                            }();
                            float adjRest = s->tabFlowLeft
                                + static_cast<float>(siblingPos) * s->tabPitch;
                            {
                                ui::WindowViewModel vmNow = BuildVm(*s);
                                D2D1_RECT_F adjRc{};
                                if (s->renderer.TabItemRect(vmNow,
                                        static_cast<float>(s->compositor.Width()),
                                        siblingPos, &adjRc))
                                    adjRest = adjRc.left;
                            }
                            const float adjCenter = adjRest + adjOff * s->tabPitch
                                + s->tabSlotW * 0.5f;
                            if (dx < 0 && s->tabDragFloatLeft < adjCenter) blockShift = -1;
                            else if (dx > 0 && s->tabDragFloatLeft
                                     + s->tabDragSlots * s->tabSlotW > adjCenter)
                                blockShift = 1;
                            if (blockShift != 0 && adjTab) {
                                s->tabDragRunPos = app::MoveTabRun(
                                    s->tabOrder, runPos, runLen, blockShift);
                                const float start = static_cast<float>(-blockShift * runLen)
                                    + adjOff;
                                if (std::abs(start) >= 0.01f) {
                                    s->tabTracks[adjTab] = AppState::TabTrack{
                                        start, 150, std::chrono::steady_clock::now() };
                                    s->tabOffsets[adjTab] = start;
                                }
                            }
                        }
                        InvalidateRect(hwnd, nullptr, FALSE);
                        return 0;
                    }
                    if (std::abs(dx) >= 2) { // 2px deadzone against jitter, as in TabBar
                        s->tabDragLastX = mx;
                        int cur = -1;
                        for (int p = 0; p < static_cast<int>(s->tabOrder.size()); ++p)
                            if (s->tabOrder[p] == s->tabDragIndex) { cur = p; break; }
                        const int n = static_cast<int>(s->tabOrder.size());
                        const int adj = dx < 0 ? cur - 1 : cur + 1;
                        int swapWith = -1;
                        if (cur >= 0 && adj >= 0 && adj < n) {
                            const int adjIdx = s->tabOrder[adj];
                            const app::LayoutTab* adjTab =
                                (adjIdx >= 0 && adjIdx < static_cast<int>(s->window_tabs.items.size()))
                                    ? s->window_tabs.items[static_cast<size_t>(adjIdx)].get() : nullptr;
                            const int dragGid =
                                s->window_tabs.items[static_cast<size_t>(s->tabDragIndex)]->tab_group;
                            const int adjGid = adjTab ? adjTab->tab_group : 0;
                            if (dragGid != 0 && adjGid == 0) {
                                // A group member crossing a free tab moves the
                                // free tab across the whole group. This keeps
                                // the group contiguous without silently
                                // removing the dragged member from it.
                                ui::WindowViewModel vmNow = BuildVm(*s);
                                const float ww = static_cast<float>(s->compositor.Width());
                                D2D1_RECT_F adjRc{};
                                if (s->renderer.TabItemRect(vmNow, ww, adj, &adjRc)) {
                                    const auto off = s->tabOffsets.find(adjTab);
                                    const float adjOff = off != s->tabOffsets.end()
                                        ? off->second : 0.0f;
                                    const float adjCenter = adjRc.left + adjOff * s->tabPitch
                                        + s->tabSlotW * 0.5f;
                                    const bool crossed = dx < 0
                                        ? s->tabDragFloatLeft < adjCenter
                                        : s->tabDragFloatLeft + s->tabSlotW > adjCenter;
                                    if (crossed) {
                                        const std::vector<int> oldOrder = s->tabOrder;
                                        std::vector<int> groupOf(s->window_tabs.items.size());
                                        for (size_t i = 0; i < s->window_tabs.items.size(); ++i)
                                            groupOf[i] = s->window_tabs.items[i]->tab_group;
                                        D2D1_RECT_F oldChip{};
                                        int chipIndex = -1;
                                        for (int gi = 0;
                                             gi < static_cast<int>(vmNow.tab_groups.size()); ++gi) {
                                            if (vmNow.tab_groups[static_cast<size_t>(gi)].id == dragGid) {
                                                if (s->renderer.TabGroupChipRect(
                                                        vmNow, ww, gi, &oldChip))
                                                    chipIndex = gi;
                                                break;
                                            }
                                        }
                                        if (app::MoveTabGroupAcrossFreeTab(
                                                s->tabOrder, groupOf, cur, dx < 0 ? -1 : 1)) {
                                            ui::WindowViewModel vmAfter = BuildVm(*s);
                                            for (int newPos = 0; newPos < n; ++newPos) {
                                                const int tabIndex = s->tabOrder[
                                                    static_cast<size_t>(newPos)];
                                                if (tabIndex == s->tabDragIndex) continue;
                                                const auto old = std::find(oldOrder.begin(),
                                                    oldOrder.end(), tabIndex);
                                                if (old == oldOrder.end()) continue;
                                                const int oldPos = static_cast<int>(
                                                    std::distance(oldOrder.begin(), old));
                                                if (oldPos == newPos) continue;
                                                D2D1_RECT_F oldRc{}, newRc{};
                                                if (!s->renderer.TabItemRect(vmNow, ww, oldPos, &oldRc) ||
                                                    !s->renderer.TabItemRect(vmAfter, ww, newPos, &newRc))
                                                    continue;
                                                const app::LayoutTab* tab = s->window_tabs.items[
                                                    static_cast<size_t>(tabIndex)].get();
                                                const auto current = s->tabOffsets.find(tab);
                                                const float currentPx = current != s->tabOffsets.end()
                                                    ? current->second * s->tabPitch : 0.0f;
                                                const float start = (oldRc.left + currentPx - newRc.left)
                                                    / s->tabPitch;
                                                s->tabTracks[tab] = AppState::TabTrack{
                                                    start, 150, std::chrono::steady_clock::now()};
                                                s->tabOffsets[tab] = start;
                                            }
                                            if (chipIndex >= 0) {
                                                D2D1_RECT_F newChip{};
                                                if (s->renderer.TabGroupChipRect(
                                                        vmAfter, ww, chipIndex, &newChip)) {
                                                    const auto current = s->chipOffsets.find(dragGid);
                                                    const float currentPx = current != s->chipOffsets.end()
                                                        ? current->second : 0.0f;
                                                    const float start = oldChip.left + currentPx
                                                        - newChip.left;
                                                    s->chipTracks[dragGid] = AppState::TabTrack{
                                                        start, 150,
                                                        std::chrono::steady_clock::now()};
                                                    s->chipOffsets[dragGid] = start;
                                                }
                                            }
                                        }
                                    }
                                }
                            } else if (adjGid != 0 && adjGid != dragGid) {
                                // Group neighbor: hop the WHOLE run (expanded
                                // or collapsed) past the dragged tab, so the
                                // tab can never land between group members.
                                std::vector<int> groupOf(s->window_tabs.items.size());
                                for (size_t i = 0; i < s->window_tabs.items.size(); ++i)
                                    groupOf[i] = s->window_tabs.items[i]->tab_group;
                                const app::GroupRun run =
                                    app::FindGroupRun(s->tabOrder, groupOf, adj, adjGid);
                                if (run.len > 0) {
                                    ui::WindowViewModel vmNow = BuildVm(*s);
                                    const float ww = static_cast<float>(s->compositor.Width());
                                    float blockLeft = 0.0f, blockRight = 0.0f, blockOff = 0.0f;
                                    bool haveBlock = false;
                                    int chipGi = -1; // collapsed: vm.tab_groups index
                                    D2D1_RECT_F rcFirst{}, rcLast{};
                                    if (s->renderer.TabItemRect(vmNow, ww, run.pos, &rcFirst) &&
                                        s->renderer.TabItemRect(vmNow, ww,
                                            run.pos + run.len - 1, &rcLast)) {
                                        blockLeft = rcFirst.left;
                                        blockRight = rcLast.right;
                                        const int fIdx = s->tabOrder[static_cast<size_t>(run.pos)];
                                        if (fIdx >= 0 &&
                                            fIdx < static_cast<int>(s->window_tabs.items.size())) {
                                            const auto oit = s->tabOffsets.find(
                                                s->window_tabs.items[static_cast<size_t>(fIdx)].get());
                                            if (oit != s->tabOffsets.end())
                                                blockOff = oit->second * s->tabPitch;
                                        }
                                        haveBlock = true;
                                    } else {
                                        // Collapsed group: the chip is the block.
                                        for (int gi = 0;
                                             gi < static_cast<int>(vmNow.tab_groups.size()); ++gi) {
                                            if (vmNow.tab_groups[static_cast<size_t>(gi)].id
                                                    != adjGid)
                                                continue;
                                            D2D1_RECT_F chipRc{};
                                            if (s->renderer.TabGroupChipRect(
                                                    vmNow, ww, gi, &chipRc)) {
                                                chipGi = gi;
                                                blockLeft = chipRc.left;
                                                blockRight = chipRc.right;
                                                const auto oit = s->chipOffsets.find(adjGid);
                                                if (oit != s->chipOffsets.end())
                                                    blockOff = oit->second;
                                                haveBlock = true;
                                            }
                                            break;
                                        }
                                    }
                                    if (haveBlock &&
                                        app::ChipBlockCrossed(s->tabDragFloatLeft, s->tabSlotW,
                                            (blockLeft + blockRight) * 0.5f + blockOff, dx)) {
                                        // The run slides one slot against the
                                        // drag direction (MoveTabRun keeps the
                                        // group contiguous by construction).
                                        const int dir = dx < 0 ? 1 : -1;
                                        const int newRunPos = app::MoveTabRun(
                                            s->tabOrder, run.pos, run.len, dir);
                                        ui::WindowViewModel vmAfter = BuildVm(*s);
                                        if (chipGi >= 0) {
                                            D2D1_RECT_F newRc{};
                                            if (s->renderer.TabGroupChipRect(
                                                    vmAfter, ww, chipGi, &newRc)) {
                                                const float startPx = app::DisplacedRestDelta(
                                                    blockLeft, blockOff, newRc.left);
                                                if (std::abs(startPx) >= 1.0f) {
                                                    s->chipTracks[adjGid] = AppState::TabTrack{
                                                        startPx, 150,
                                                        std::chrono::steady_clock::now() };
                                                    s->chipOffsets[adjGid] = startPx;
                                                }
                                            }
                                        } else if (s->tabPitch > 0.0f) {
                                            // Every visible member slides one
                                            // slot; track each from where it
                                            // visibly sits now.
                                            for (int p = newRunPos;
                                                 p < newRunPos + run.len && p < n; ++p) {
                                                const int tIdx = s->tabOrder[static_cast<size_t>(p)];
                                                if (tIdx < 0 ||
                                                    tIdx >= static_cast<int>(s->window_tabs.items.size()))
                                                    continue;
                                                const app::LayoutTab* member =
                                                    s->window_tabs.items[static_cast<size_t>(tIdx)].get();
                                                float oldRest = s->tabFlowLeft
                                                    + static_cast<float>(p - dir) * s->tabPitch;
                                                D2D1_RECT_F oldRc{}, newRc{};
                                                if (s->renderer.TabItemRect(
                                                        vmNow, ww, p - dir, &oldRc))
                                                    oldRest = oldRc.left;
                                                if (!s->renderer.TabItemRect(
                                                        vmAfter, ww, p, &newRc))
                                                    continue; // hidden: no visual to animate
                                                float memberOff = 0.0f;
                                                const auto oit = s->tabOffsets.find(member);
                                                if (oit != s->tabOffsets.end())
                                                    memberOff = oit->second * s->tabPitch;
                                                const float startPx = app::DisplacedRestDelta(
                                                    oldRest, memberOff, newRc.left);
                                                const float start = startPx / s->tabPitch;
                                                if (std::abs(start) >= 0.01f) {
                                                    s->tabTracks[member] = AppState::TabTrack{
                                                        start, 150,
                                                        std::chrono::steady_clock::now() };
                                                    s->tabOffsets[member] = start;
                                                }
                                            }
                                        }
                                    }
                                }
                            } else {
                                const float adjOff = [&]() {
                                    if (!adjTab) return 0.0f;
                                    const auto oit = s->tabOffsets.find(adjTab);
                                    return oit != s->tabOffsets.end() ? oit->second : 0.0f;
                                }();
                                // Chip offsets make slots non-uniform: ask the
                                // renderer for this slot's rest rect instead of
                                // extrapolating from the pitch.
                                float adjRest = s->tabFlowLeft
                                    + static_cast<float>(adj) * s->tabPitch;
                                {
                                    ui::WindowViewModel vmNow = BuildVm(*s);
                                    D2D1_RECT_F adjRc{};
                                    if (s->renderer.TabItemRect(vmNow,
                                            static_cast<float>(s->compositor.Width()),
                                            adj, &adjRc))
                                        adjRest = adjRc.left;
                                }
                                const float adjCenter = adjRest + adjOff * s->tabPitch
                                    + s->tabSlotW * 0.5f;
                                if ((dx < 0 && s->tabDragFloatLeft < adjCenter) ||
                                    (dx > 0 && s->tabDragFloatLeft + s->tabSlotW > adjCenter))
                                    swapWith = adj;
                            }
                        }
                        if (swapWith >= 0) {
                            const int siblingIdx = s->tabOrder[swapWith];
                            std::swap(s->tabOrder[cur], s->tabOrder[swapWith]);
                            const app::LayoutTab* sibling =
                                (siblingIdx >= 0 && siblingIdx < static_cast<int>(s->window_tabs.items.size()))
                                    ? s->window_tabs.items[static_cast<size_t>(siblingIdx)].get() : nullptr;
                            if (sibling) {
                                const auto off = s->tabOffsets.find(sibling);
                                const float curOff = off != s->tabOffsets.end() ? off->second : 0.0f;
                                const float start = static_cast<float>(swapWith) + curOff
                                    - static_cast<float>(cur);
                                if (std::abs(start) >= 0.01f) {
                                    s->tabTracks[sibling] = AppState::TabTrack{
                                        start, 150, std::chrono::steady_clock::now() };
                                    s->tabOffsets[sibling] = start;
                                }
                            }
                        }
                    }
                    InvalidateRect(hwnd, nullptr, FALSE);
                    return 0;
                }
            }
        }

        if (s->marqueeButton) {
            if ((wParam & s->marqueeButton) == 0 || !MatchesMarqueeTab(*s, ActiveTab(*s))) {
                CancelMarquee(*s);
                if (GetCapture() == hwnd) ReleaseCapture();
            } else {
                if ((GetKeyState(VK_CONTROL) & 0x8000) != 0 ||
                    (GetKeyState(VK_SHIFT) & 0x8000) != 0 ||
                    (GetKeyState(VK_MENU) & 0x8000) != 0)
                    s->blankClickTab = nullptr;
                UpdateMarquee(*s, POINT{mx, my});
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }

        // Drag-out threshold (1B-2): left button held after a row click.
        if (s->dragPending) {
            if (!ListRowClickMatches(*s) || (GetKeyState(VK_LBUTTON) & 0x8000) == 0) {
                CancelPendingListRowClick(*s);
                if (s->renameClickCandidate && s->renameClickDue == 0)
                    CancelRenameClick(*s);
            } else if (std::abs(mx - s->dragStartPt.x) >= GetSystemMetrics(SM_CXDRAG) ||
                       std::abs(my - s->dragStartPt.y) >= GetSystemMetrics(SM_CYDRAG)) {
                s->dragPending = false;
                CancelRenameClick(*s);
                StartDragOut(*s);
                return 0;
            }
        }

        if (s->starDragPending || s->starDragActive) {
            if ((GetKeyState(VK_LBUTTON) & 0x8000) == 0) {
                s->starDragPending = false;
                s->starDragActive = false;
                s->starDragPath.clear();
                s->dropSidebar = -1;
            } else {
                if (!s->starDragActive &&
                    (std::abs(mx - s->starDragStartPt.x) >= GetSystemMetrics(SM_CXDRAG) ||
                     std::abs(my - s->starDragStartPt.y) >= GetSystemMetrics(SM_CYDRAG))) {
                    s->starDragActive = true;
                    s->starDragPending = false;
                }
                if (s->starDragActive) {
                    ui::WindowViewModel dragVm = BuildVm(*s);
                    const D2D1_RECT_F dragRect = D2D1::RectF(
                        0, 0, static_cast<float>(s->compositor.Width()),
                        static_cast<float>(s->compositor.Height()));
                    const D2D1_RECT_F sidebar = s->renderer.SidebarRect(
                        dragRect.right, dragRect.bottom);
                    const float max_scroll = s->renderer.SidebarMaxScroll(
                        dragVm, dragRect.right, dragRect.bottom);
                    if (my < sidebar.top + 28.0f * s->scale) {
                        s->sidebarScroll = std::max(
                            0.0f, s->sidebarScroll - 8.0f * s->scale);
                        dragVm = BuildVm(*s);
                    } else if (my > sidebar.bottom - 170.0f * s->scale) {
                        s->sidebarScroll = std::min(
                            max_scroll, s->sidebarScroll + 8.0f * s->scale);
                        dragVm = BuildVm(*s);
                    }
                    const ui::HitTestResult target = s->renderer.HitTest(
                        dragVm, dragRect, static_cast<float>(mx), static_cast<float>(my));
                    const app::StarredItem* item = s->places.FindStarred(target.path);
                    if (target.region == ui::HitTestResult::SidebarItem && item &&
                        item->kind == app::PlaceItemKind::Folder) {
                        const auto folders = s->places.StarredFolderPaths();
                        const auto found = std::find_if(
                            folders.begin(), folders.end(), [&](const auto& path) {
                                return _wcsicmp(path.c_str(), target.path.c_str()) == 0;
                            });
                        if (found != folders.end()) {
                            s->starDragTarget = static_cast<size_t>(found - folders.begin());
                            s->dropSidebar = target.index;
                        }
                    } else {
                        s->dropSidebar = -1;
                    }
                    InvalidateRect(hwnd, nullptr, FALSE);
                    return 0;
                }
            }
        }

        // Tag reorder drag (QFluentKit TabBar model): the dragged tag follows
        // cursor deltas 1:1 and swaps with a sibling on center crossing.
        if (s->tagDragPending || s->tagDragActive) {
            if ((GetKeyState(VK_LBUTTON) & 0x8000) == 0) {
                s->tagDragPending = false;
                s->tagDragActive = false;
                s->tagDragTag = -1;
                s->tagDragPath.clear();
                s->tagOrder.clear();
                s->tagGapVisible = false;
                s->tagGapFrom = s->tagGapTo = s->tagGapLineY = 0.0f;
            } else {
                if (!s->tagDragActive &&
                    std::abs(my - s->tagDragStartPt.y) >= 2 && // TabBar starts on a 2px delta
                    s->tagDragTag >= 0 &&
                    s->tagDragTag < static_cast<int>(s->places.tags.size()) &&
                    s->renderer.EffectiveSidebarWidth(static_cast<float>(s->compositor.Width()))
                        > 60.0f * s->scale) {
                    // Capture the tag flow geometry once so the gesture can map
                    // cursor deltas 1:1 and evaluate sibling-center crossings.
                    ui::WindowViewModel vm0 = BuildVm(*s);
                    const float w0 = static_cast<float>(s->compositor.Width());
                    const float h0 = static_cast<float>(s->compositor.Height());
                    int g0 = -1;
                    for (int g = 0; g < static_cast<int>(vm0.sidebar.size()); ++g) {
                        if (!vm0.sidebar[g].items.empty() && vm0.sidebar[g].items[0].is_tag) {
                            g0 = g;
                            break;
                        }
                    }
                    const int n0 = g0 >= 0 ? static_cast<int>(vm0.sidebar[g0].items.size()) : 0;
                    D2D1_RECT_F first{}, last{}, self{};
                    if (n0 == static_cast<int>(s->places.tags.size()) &&
                        s->renderer.TagItemRect(vm0, w0, h0, g0, 0, &first) &&
                        s->renderer.TagItemRect(vm0, w0, h0, g0, n0 - 1, &last) &&
                        s->renderer.TagItemRect(vm0, w0, h0, g0, s->tagDragTag, &self)) {
                        s->tagDragActive = true;
                        s->tagFlowTop = first.top;
                        s->tagFlowBottom = last.bottom;
                        s->tagSlotH = self.bottom - self.top;
                        s->tagPitch = n0 >= 2 ? (last.top - first.top) / (n0 - 1) : s->tagSlotH;
                        s->tagDragFloatTop = self.top;
                        s->tagDragGrabDy = static_cast<float>(my) - self.top;
                        s->tagDragY = (self.top + self.bottom) * 0.5f;
                        s->tagDragLastY = my;
                        s->tagTracks.clear();
                        s->tagOffsets.clear();
                        s->tagOrder.resize(s->places.tags.size());
                        for (int i = 0; i < static_cast<int>(s->tagOrder.size()); ++i)
                            s->tagOrder[i] = i;
                        // The indicator starts at the grabbed slot, no chase yet.
                        s->tagGapVisible = true;
                        s->tagGapLineY = self.top;
                        s->tagGapFrom = s->tagGapTo = self.top;
                        s->tagGapT0 = std::chrono::steady_clock::now();
                    } else {
                        s->tagDragPending = false; // geometry unavailable: plain click
                    }
                }
                if (s->tagDragActive) {
                    const int dy = my - s->tagDragLastY;
                    if (std::abs(dy) >= 2) { // 2px deadzone against jitter, as in TabBar
                        s->tagDragLastY = my;
                        // Grab-relative position keeps the tag glued to the cursor
                        // even after clamping at a flow edge (TabBar edge behavior).
                        s->tagDragFloatTop = std::clamp(
                            static_cast<float>(my) - s->tagDragGrabDy, s->tagFlowTop,
                            std::max(s->tagFlowTop, s->tagFlowBottom - s->tagSlotH));
                        s->tagDragY = s->tagDragFloatTop + s->tagSlotH * 0.5f;
                        int cur = -1;
                        for (int p = 0; p < static_cast<int>(s->tagOrder.size()); ++p)
                            if (s->tagOrder[p] == s->tagDragTag) { cur = p; break; }
                        const int n = static_cast<int>(s->tagOrder.size());
                        if (cur >= 0 && s->tagPitch > 0.0f) {
                            // SortableJS-style insertion target: the dragged card's
                            // center maps straight to a flow slot, so a fast flick
                            // crosses several rows in a single mouse event.
                            const int target = std::clamp(
                                static_cast<int>((s->tagDragY - s->tagFlowTop) / s->tagPitch),
                                0, n - 1);
                            if (target != cur) {
                                const auto now = std::chrono::steady_clock::now();
                                std::vector<int> next = s->tagOrder;
                                const int dragged = next[static_cast<size_t>(cur)];
                                next.erase(next.begin() + cur);
                                next.insert(next.begin() + target, dragged);
                                // FLIP: every shifted sibling slides from its current
                                // (possibly mid-flight) visual position to its new slot.
                                for (int pos = 0; pos < n; ++pos) {
                                    const int idx = next[static_cast<size_t>(pos)];
                                    if (idx == dragged) continue;
                                    int oldPos = -1;
                                    for (int p = 0; p < n; ++p)
                                        if (s->tagOrder[static_cast<size_t>(p)] == idx) {
                                            oldPos = p;
                                            break;
                                        }
                                    if (oldPos < 0 || oldPos == pos) continue;
                                    const std::wstring& label =
                                        s->places.tags[static_cast<size_t>(idx)].name;
                                    const auto off = s->tagOffsets.find(label);
                                    const float curOff =
                                        off != s->tagOffsets.end() ? off->second : 0.0f;
                                    const float start = static_cast<float>(oldPos) + curOff
                                        - static_cast<float>(pos);
                                    if (std::abs(start) >= 0.01f) {
                                        s->tagTracks[label] = AppState::TagTrack{
                                            start, 180, now };
                                        s->tagOffsets[label] = start;
                                    }
                                }
                                s->tagOrder = std::move(next);
                                // The insertion indicator chases the new gap.
                                const float lineTarget =
                                    s->tagFlowTop + static_cast<float>(target) * s->tagPitch;
                                if (lineTarget != s->tagGapTo) {
                                    s->tagGapFrom = s->tagGapLineY;
                                    s->tagGapTo = lineTarget;
                                    s->tagGapT0 = now;
                                }
                            }
                        }
                    }
                    InvalidateRect(hwnd, nullptr, FALSE);
                    return 0;
                }
            }
        }

        // Sidebar section header drag: past a small deadzone the press turns into
        // a reorder and the insertion line follows the cursor.
        if (s->groupDragPending || s->groupDragActive) {
            if ((GetKeyState(VK_LBUTTON) & 0x8000) == 0) {
                ResetSidebarGroupDrag(*s);
                if (GetCapture() == hwnd) ReleaseCapture();
                InvalidateRect(hwnd, nullptr, FALSE);
            } else {
                if (!s->groupDragActive && s->groupDragId >= 0 &&
                    std::abs(my - s->groupDragStartPt.y) >= kSidebarDragDeadzonePx) {
                    s->groupDragActive = true;
                }
                if (s->groupDragActive) {
                    UpdateSidebarGroupDrag(*s, my);
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
        }

        // Quick-access pin drag: past the deadzone the press becomes a reorder.
        if (s->pinDragPending || s->pinDragActive) {
            if ((GetKeyState(VK_LBUTTON) & 0x8000) == 0) {
                ResetSidebarPinDrag(*s);
                if (GetCapture() == hwnd) ReleaseCapture();
                InvalidateRect(hwnd, nullptr, FALSE);
            } else {
                if (!s->pinDragActive && !s->pinDragPath.empty() &&
                    std::abs(my - s->pinDragStartPt.y) >= kSidebarDragDeadzonePx) {
                    s->pinDragActive = true;
                }
                if (s->pinDragActive) {
                    UpdateSidebarPinDrag(*s, my);
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
        }

        if (!s->mouseLeaveTracked) {
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
            s->mouseLeaveTracked = TrackMouseEvent(&tme) != FALSE;
        }

        const ui::WindowViewModel& vm = HitTestVm(*s);
        D2D1_RECT_F rect = D2D1::RectF(0, 0, (float)s->compositor.Width(), (float)s->compositor.Height());
        ui::HitTestResult hit = s->renderer.HitTest(vm, rect, (float)mx, (float)my);
        if (UpdateHoverFromHit(*s, hit, POINT{mx, my})) {
            if (hit.region == ui::HitTestResult::SidebarItem && fs::IsUncPath(hit.path))
                RequestUncProbe(*s, hit.path);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        const D2D1_RECT_F list = ListRect(*s);
        bool sbHit = (mx >= list.right - 14 * s->scale && mx < list.right &&
                      my >= list.top && my < list.bottom);
        if (sbHit != s->scrollbarHovered) {
            s->scrollbarHovered = sbHit;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
}

LRESULT HandleMouseLeave(AppState* s, HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        (void)msg;
        (void)wParam;
        (void)lParam;
        if (s) {
            s->mouseLeaveTracked = false;
            s->scrollbarHovered = false;
            s->hoverRow = -1;
            s->hoverPaneIndex = -1;
            s->ctxHoverSince = 0;
            s->breadcrumbHover = -1;
            s->hoverRegion = 0;
            s->hoverControlIndex = -1;
            s->hoverSubIndex = -1;
            s->hoverPath.clear();
            s->hoverLabel.clear();
            s->hoverSince = 0;
            s->tooltipText.clear();
            if (GetCapture() != hwnd) s->dragPending = false;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
}

LRESULT HandleLButtonDown(AppState* s, HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        if (!s) return DefWindowProcW(hwnd, msg, wParam, lParam);
        if (s->marqueeButton == MK_RBUTTON) return 0;
        s->nameSelectionCycle = {};
        s->blankDoubleTab = nullptr;
        s->blankDoublePending = false;
        int mx = GET_X_LPARAM(lParam);
        int my = GET_Y_LPARAM(lParam);
        CancelRenameClick(*s);
        CancelScrollAnimation(*s);
        // Commit explicitly before changing pane/selection; a click on a
        // non-focusable part of the owner need not produce WM_KILLFOCUS.
        if (s->renameIndex >= 0) HideRenameOverlay(*s, true);
        ui::WindowViewModel vm = BuildVm(*s, false);
        D2D1_RECT_F rect = D2D1::RectF(0, 0, (float)s->compositor.Width(), (float)s->compositor.Height());
        ui::HitTestResult hit = s->renderer.HitTest(vm, rect, (float)mx, (float)my);
        if (s->addressEditing && !s->addressSearching &&
            hit.region != ui::HitTestResult::AddressBar) {
            HideAddressEditor(*s, false);
        }
        if (s->addressSearching && hit.region != ui::HitTestResult::AddressSearchInput &&
            hit.region != ui::HitTestResult::AddressSearchScope &&
            hit.region != ui::HitTestResult::AddressSearchMode &&
            hit.region != ui::HitTestResult::AddressSearchContent &&
            hit.region != ui::HitTestResult::AddressSearchOptions &&
            hit.region != ui::HitTestResult::ContentIndexManage &&
            hit.region != ui::HitTestResult::NetworkSearchAdd &&
            hit.region != ui::HitTestResult::AddressSearchClear &&
            hit.region != ui::HitTestResult::AddressSearchClose) {
            HideAddressEditor(*s, false);
        }
        if (s->filterEditing && hit.region != ui::HitTestResult::FilterBox &&
            hit.region != ui::HitTestResult::FilterClear) {
            HideFilterEditor(*s, true);
        }
        if (BeginSettingsPointer(*s, hit)) return 0;
        if (hit.pane_index >= 0) {
            if (app::Pane* p = PaneAtSlot(*s, hit.pane_index)) FocusPane(*s, p);
        }
        if (hit.region == ui::HitTestResult::PaneHeader && hit.pane_index >= 0) {
            s->paneDragPending = true;
            s->paneDragging = false;
            s->paneDragLayoutIndex = static_cast<int>(s->window_tabs.active);
            s->paneDragPaneIndex = hit.pane_index;
            s->paneDragStartPt = POINT{ mx, my };
            SetCapture(hwnd);
            return 0;
        }
        if (HandleChangeClick(*s, hit, POINT{mx, my})) {
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        if (hit.region == ui::HitTestResult::TrayCard && hit.index == 0) {
            const auto top = TrayDeckEntries(s->tray, static_cast<size_t>(TrayStackTop(*s)), 1);
            if (!top.empty()) {
                s->dragPending = false;
                s->trayDrag = AppState::TrayDrag{};
                s->trayDrag.pending = true;
                s->trayDrag.path = top.front().item->path;
                s->trayDrag.x0 = mx;
                s->trayDrag.y0 = my;
                s->trayDrag.last_x = mx;
                s->trayDrag.last_t = TrayAnimationNow();
                SetCapture(hwnd);
                return 0;
            }
        }
        if (hit.region == ui::HitTestResult::TrayPrev) {
            s->dragPending = false;
            TrayStepBack(*s);
            return 0;
        }
        if (hit.region == ui::HitTestResult::TrayNext) {
            s->dragPending = false;
            ThrowTrayTop(*s, -1.0f, -30.0f, -10.0f);
            return 0;
        }
        if (HandleColumnStripMouseDown(*s, vm, hit, mx)) {
            s->dragPending = false;
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        if (hit.region == ui::HitTestResult::DetailsResize) {
            s->dragPending = false;
            s->detailsPanelResizing = true;
            s->terminalPanelResizing = s->showTerminalPanel;
            if (s->terminalPanelResizing) s->renderer.SnapTerminalPanel();
            SetCapture(hwnd);
            return 0;
        }
        if (hit.region == ui::HitTestResult::DetailsPreviewEnable) {
            s->detailsPreviewEnabled = !s->detailsPreviewEnabled;
            s->detailsScrollMotion.Reset();
            s->detailsScroll = 0;
            if (!s->detailsPreviewEnabled) {
                s->detailsPreviewPanning = false;
                s->renderer.EndDetailsPreviewPan();
            }
            s->dragPending = false;
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        if (hit.region == ui::HitTestResult::DetailsPreviewToggle) {
            // Sample a pending fold before switching direction between paints.
            TickVisualAnimations(*s);
            s->detailsPreviewOnly = !s->detailsPreviewOnly;
            s->detailsPreviewExpansionFrom = s->detailsPreviewExpansion;
            if (s->renderer.MotionEnabled() && !s->shot_high_contrast) {
                s->detailsPreviewFoldStart = app::PaneAnimationTimeMs();
            } else {
                s->detailsPreviewExpansion = s->detailsPreviewExpansionFrom = s->detailsPreviewOnly ? 1.0f : 0.0f;
                s->detailsPreviewFoldStart = 0;
            }
            s->detailsScrollMotion.Reset();
            s->detailsScroll = 0;
            s->dragPending = false;
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        if (hit.region == ui::HitTestResult::DetailsPreview) {
            s->dragPending = false;
            return 0;
        } else if (hit.region == ui::HitTestResult::ColumnDivider) {
            if (s->renameIndex >= 0) HideRenameOverlay(*s, true);
            s->dragPending = false;
            s->columnResizing = true;
            if (auto* resizePane = PaneAtSlot(*s, hit.pane_index)) {
                if (auto* tab = resizePane->ActiveTab(); tab && hit.pane_index >= 0 &&
                    hit.pane_index < static_cast<int>(vm.pane_slots.size())) {
                    const auto& slot = vm.pane_slots[static_cast<size_t>(hit.pane_index)];
                    const auto columns = s->renderer.DetailsColumns(
                        s->renderer.PaneBodyBounds(slot.pane, slot.rect), slot.pane);
                    using K = ui::MainRenderer::ColumnKind;
                    for (int i = 0; i < columns.count; ++i) {
                        const K kind = columns.kinds[i];
                        const int stored = kind == K::Date ? 0 : kind == K::Type ? 1 : kind == K::Size ? 2 : kind == K::Cloud ? 3 : -1;
                        if (stored >= 0) {
                            if (slot.pane.HasPathColumn()) tab->PathColumnDividers()[stored + 1] = columns.widths[i] / s->scale;
                            else tab->details_column_dividers[stored] = columns.widths[i] / s->scale;
                        } else if (slot.pane.HasPathColumn() && kind == K::Name && columns.Has(K::Path)) {
                            tab->PathColumnDividers()[0] = columns.widths[i] / s->scale;
                        }
                    }
                }
            }
            s->columnResizeIndex = hit.index;
            s->columnResizePane = hit.pane_index;
            s->columnResizeLastX = static_cast<float>(mx);
            s->hoverRegion = static_cast<int>(ui::HitTestResult::ColumnDivider);
            s->hoverControlIndex = hit.index;
            s->hoverPaneIndex = hit.pane_index;
            SetCapture(hwnd);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        } else if (hit.region == ui::HitTestResult::Splitter) {
            s->dragPending = false;
            s->splitterDragging = true;
            s->splitterDragIndex = hit.index;
            if (hit.index >= 0 && hit.index < static_cast<int>(vm.splitters.size())) {
                s->splitterParentBounds = vm.splitters[static_cast<size_t>(hit.index)].parent_bounds;
                s->splitterOrientation = vm.splitters[static_cast<size_t>(hit.index)].vertical
                    ? app::SplitOrientation::Vertical : app::SplitOrientation::Horizontal;
            }
            SetCapture(hwnd);
            InvalidateRect(hwnd, nullptr, FALSE);
        } else if (hit.region == ui::HitTestResult::Scrollbar) {
            s->dragPending = false;
            CancelScrollAnimation(*s);
            s->sidebarScrollMotion.Reset();
            s->horizontalScrollMotion.Reset();
            D2D1_RECT_F track{}, thumb{};
            float maxScroll = 0.0f;
            app::Tab* tab = ActiveTab(*s);
            s->scrollbarHorizontal = hit.sub_index == 1;
            s->scrollbarSidebar = hit.sub_index == 2;
            const auto& scrollPane = hit.pane_index >= 0 && hit.pane_index < static_cast<int>(vm.pane_slots.size())
                ? vm.pane_slots[static_cast<size_t>(hit.pane_index)].pane : vm.pane;
            const bool hasGeometry = s->scrollbarSidebar
                ? s->renderer.SidebarScrollbarGeometry(vm, rect.right, rect.bottom,
                                                       track, thumb, maxScroll)
                : s->scrollbarHorizontal
                ? HorizontalScrollbarGeometry(*s, scrollPane, track, thumb, maxScroll)
                : vm.settings_open
                ? s->renderer.SettingsScrollbarGeometry(vm, rect.right, rect.bottom,
                                                        track, thumb, maxScroll)
                : ScrollbarGeometry(*s, scrollPane, track, thumb, maxScroll);
            if (tab && hasGeometry) {
                const bool outside = s->scrollbarHorizontal
                    ? (mx < thumb.left || mx >= thumb.right)
                    : (my < thumb.top || my >= thumb.bottom);
                if (outside) {
                    const float travel = std::max(1.0f,
                        s->scrollbarHorizontal
                            ? (track.right-track.left)-(thumb.right-thumb.left)
                            : (track.bottom-track.top)-(thumb.bottom-thumb.top));
                    const float pointer = s->scrollbarHorizontal ? mx-track.left : my-track.top;
                    const float thumbExtent = s->scrollbarHorizontal
                        ? thumb.right-thumb.left : thumb.bottom-thumb.top;
                    const float value = std::clamp((pointer-thumbExtent*0.5f)*maxScroll/travel,
                                                   0.0f,maxScroll);
                    if (s->scrollbarSidebar) s->sidebarScroll=value;
                    else if (s->scrollbarHorizontal) tab->scroll_x=value;
                    else {
                        SetSmoothScrollOffset(*s, *tab, value, maxScroll);
                        s->scrollTargetY = value;
                        if (!vm.settings_open) MaybePrefetchSearchPage(*s);
                    }
                }
                s->scrollbarGrabOffset = outside ? (thumb.bottom - thumb.top) * 0.5f : my - thumb.top;
                s->scrollbarDragging = true;
                s->scrollbarDragStartX = mx;
                s->scrollbarDragStartY = my;
                s->scrollbarDragStartScroll = s->scrollbarSidebar ? s->sidebarScroll
                    : s->scrollbarHorizontal ? tab->scroll_x
                    : vm.settings_open ? s->settings.scroll() : tab->scroll_y;
                SetCapture(hwnd);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        } else if (hit.region == ui::HitTestResult::Row && hit.index >= 0) {
            const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            app::Tab* tab = ActiveTab(*s);
            const bool renameCandidate = !ctrl && !shift && tab && !tab->net_readonly &&
                s->renameIndex < 0 && tab->SelectedCount() == 1 &&
                tab->selected_index == hit.index && tab->IsSelected(hit.index) &&
                PointInHitItemName(*s, vm, hit, static_cast<float>(mx), static_cast<float>(my));
            HandleListRowClick(*s, hit.index, ctrl, shift);
            if (renameCandidate && tab == ActiveTab(*s)) {
                s->renameClickCandidate = true;
                s->renameClickStarted = GetTickCount64();
                s->renameClickPane = s->pane;
                s->renameClickTab = tab;
                s->renameClickIndex = hit.index;
                s->renameClickPath = EntryFullPath(*tab, hit.index);
            }
            // Potential drag-out start; resolved by movement in WM_MOUSEMOVE.
            s->dragPending = true;
            s->dragStartPt = POINT{ mx, my };
            SetCapture(hwnd);
            InvalidateRect(hwnd, nullptr, FALSE);
        } else if (hit.region == ui::HitTestResult::TabGroup) {
            // Group chip (Chromium behavior): press arms a whole-group drag;
            // a plain release toggles collapse; right-click opens the editor.
            if (hit.index >= 0 && hit.index < static_cast<int>(vm.tab_groups.size()) &&
                s->pane) {
                const int gid = vm.tab_groups[static_cast<size_t>(hit.index)].id;
                int first = -1;
                for (int i = 0; i < static_cast<int>(s->window_tabs.items.size()); ++i)
                    if (s->window_tabs.items[static_cast<size_t>(i)]->tab_group == gid) {
                        first = i;
                        break;
                    }
                if (first >= 0) {
                    s->tabDragPending = true;
                    s->tabDragging = false;
                    s->tabDragFromChip = true;
                    s->tabDragGroupId = gid;
                    s->tabDragIndex = first;
                    s->tabDragStartPt = POINT{ mx, my };
                    SetCapture(hwnd);
                }
            }
        } else if (hit.region == ui::HitTestResult::Tab && hit.index >= 0) {
            SwitchTab(*s, hit.index);
            s->tabDragPending = true;
            s->tabDragging = false;
            s->tabDragFromChip = false;
            s->tabDragIndex = hit.index;
            s->tabDragStartPt = POINT{ mx, my };
            SetCapture(hwnd);
        } else if (hit.region == ui::HitTestResult::TabClose && hit.index >= 0) {
            CloseLayoutTab(*s, static_cast<size_t>(hit.index));
            InvalidateRect(hwnd, nullptr, FALSE);
        } else if (hit.region == ui::HitTestResult::HomeButton) {
            NavigateTo(*s, app::MakeHomePath());
        } else if (hit.region == ui::HitTestResult::HomeNetworkSettings) {
            OpenNetworkSettings(s->hwnd);
        } else if (hit.region == ui::HitTestResult::HomeCustomize) {
            if (app::Pane* pane = PaneAtSlot(*s, hit.pane_index)) FocusPane(*s, pane);
            OpenSettingsTab(*s, 11);
        } else if (hit.region == ui::HitTestResult::HomeCard) {
            if (app::Pane* pane = PaneAtSlot(*s, hit.pane_index)) FocusPane(*s, pane);
        } else if (hit.region == ui::HitTestResult::FileGroupHeader) {
            ToggleFileGroup(*s, hit.index);
        } else if (hit.region == ui::HitTestResult::HomeGroup && hit.index >= 0 && hit.index < 3) {
            if (app::Pane* pane = PaneAtSlot(*s, hit.pane_index)) FocusPane(*s, pane);
            if (auto* tab = ActiveTab(*s)) {
                CancelScrollAnimation(*s);
                const auto now = app::PaneAnimationTimeMs();
                const bool animate = s->renderer.MotionEnabled() && !s->shot_high_contrast;
                app::TickHomeGroupAnimations(*tab, now, animate);
                tab->home_collapsed_mask ^= 1u << hit.index;
                app::TickHomeGroupAnimations(*tab, now, animate);
                tab->scroll_y = std::clamp(tab->scroll_y, 0.0f, MaxScrollForActivePane(*s));
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        } else if (hit.region == ui::HitTestResult::TabScrollLeft ||
                   hit.region == ui::HitTestResult::TabScrollRight) {
            const float steps = hit.region == ui::HitTestResult::TabScrollLeft ? -1.0f : 1.0f;
            if (s->renderer.ScrollTabStrip(vm, rect.right, steps)) {
                ApplyHoverTarget(*s, s->renderer.HitTest(vm, rect, static_cast<float>(mx), static_cast<float>(my)));
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        } else if (hit.region == ui::HitTestResult::TabNew) {
            NewTab(*s, NewTabPath(*s));
        } else if (hit.region == ui::HitTestResult::ThemeToggle) {
            ToggleTheme(*s);
        } else if (hit.region == ui::HitTestResult::SettingsButton) {
            OpenSettingsTab(*s, 0);
        } else if (ActivateSettingsControl(*s, hit)) {
        } else if (hit.region == ui::HitTestResult::NavBack) {
            GoBack(*s);
        } else if (hit.region == ui::HitTestResult::NavForward) {
            GoForward(*s);
        } else if (hit.region == ui::HitTestResult::NavUp) {
            GoUp(*s);
        } else if (hit.region == ui::HitTestResult::NavRefresh) {
            RefreshActiveTab(*s);
        } else if (hit.region == ui::HitTestResult::CustomToolbarCommand) {
            DispatchMenuCommand(*s, hit.index);
        } else if (hit.region == ui::HitTestResult::NewButton) {
            if (s->menu && s->menu->IsOpen()) {
                s->menu->RequestDismiss();
            } else if (EnsureMenu(*s)) {
                const auto anchor = s->renderer.NewCommandRect(static_cast<float>(s->compositor.Width()));
                RECT toggle{static_cast<LONG>(anchor.left), static_cast<LONG>(anchor.top),
                    static_cast<LONG>(anchor.right), static_cast<LONG>(anchor.bottom)};
                MapWindowPoints(hwnd, nullptr, reinterpret_cast<POINT*>(&toggle), 2);
                s->menu->SetToggleRect(toggle);
                ShowNewDropdown(*s);
                s->menu->SetToggleRect({});
            }
        } else if (hit.region == ui::HitTestResult::BreadcrumbSegment) {
            // Empty path is the This PC segment; NavigateTo handles it.
            NavigateTo(*s, hit.path, ui::SurfaceMotion::Backward);
        } else if (hit.region == ui::HitTestResult::Copy) {
            CollectToTray(*s, false);
        } else if (hit.region == ui::HitTestResult::Cut) {
            CollectToTray(*s, true);
        } else if (hit.region == ui::HitTestResult::Paste) {
            PasteIntoCurrent(*s);
        } else if (hit.region == ui::HitTestResult::Rename) {
            ShowRenameOverlay(*s);
        } else if (hit.region == ui::HitTestResult::Delete) {
            DeleteSelected(*s, (GetKeyState(VK_SHIFT) & 0x8000) != 0);
        } else if (hit.region == ui::HitTestResult::Extract) {
            ExtractArchiveSelection(*s, false);
        } else if (hit.region == ui::HitTestResult::ExtractAll) {
            ExtractArchiveSelection(*s, true);
        } else if (hit.region == ui::HitTestResult::ArchiveAdd) {
            DispatchMenuCommand(*s, app::CmdArchiveAdd);
        } else if (hit.region == ui::HitTestResult::ArchiveDelete) {
            DispatchMenuCommand(*s, app::CmdArchiveDelete);
        } else if (hit.region == ui::HitTestResult::EmptyRecycle) {
            EmptyRecycleBin(*s);
        } else if (hit.region == ui::HitTestResult::Properties) {
            DispatchMenuCommand(*s, app::CmdProperties);
        } else if (hit.region == ui::HitTestResult::TrayRelease) {
            ReleaseTrayBatch(*s, (size_t)hit.index);
        } else if (hit.region == ui::HitTestResult::TrayClose) {
            s->tray.RemoveBatch((size_t)hit.index);
            InvalidateRect(hwnd, nullptr, FALSE);
        } else if (hit.region == ui::HitTestResult::TrayItemRemove) {
            // Dismiss: fade at the current pose without motion or particles.
            const auto& batches = s->tray.batches();
            if (hit.index >= 0 && hit.index < static_cast<int>(batches.size()) &&
                hit.sub_index >= 0 &&
                hit.sub_index < static_cast<int>(batches[(size_t)hit.index].items.size())) {
                MarkTrayExit(*s, { batches[(size_t)hit.index].items[(size_t)hit.sub_index].path },
                             false);
            }
            s->tray.RemoveItem((size_t)hit.index, (size_t)hit.sub_index);
            InvalidateRect(hwnd, nullptr, FALSE);
        } else if (hit.region == ui::HitTestResult::TrayClear) {
            // Clear: the visible cards fade out together.
            std::vector<std::wstring> all;
            for (const auto& b : s->tray.batches())
                for (const auto& item : b.items) all.push_back(item.path);
            if (!all.empty()) {
                MarkTrayExit(*s, all, true);
            }
            s->tray.Clear();
            InvalidateRect(hwnd, nullptr, FALSE);
        } else if (hit.region == ui::HitTestResult::RowFolderSize && hit.index >= 0) {
            if (app::Tab* tab = ActiveTab(*s)) {
                s->folderSizes.Calculate(EntryFullPath(*tab, hit.index));
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        } else if (hit.region == ui::HitTestResult::RowStar && hit.index >= 0) {
            if (app::Tab* tab = ActiveTab(*s)) {
                const std::wstring p = EntryFullPath(*tab, hit.index);
                if (!p.empty() && tab->snapshot &&
                    hit.index < static_cast<int>(tab->EntryCount())) {
                    const auto& entry = tab->EntryAt(static_cast<size_t>(hit.index));
                    ToggleStarred(*s, p, entry.is_dir
                        ? app::PlaceItemKind::Folder : app::PlaceItemKind::File);
                }
            }
        } else if (hit.region == ui::HitTestResult::RowNewTab && hit.index >= 0) {
            if (app::Tab* tab = ActiveTab(*s)) {
                const std::wstring p = EntryFullPath(*tab, hit.index);
                if (!p.empty()) NewTab(*s, p);
            }
        } else if (hit.region == ui::HitTestResult::RowMore && hit.index >= 0) {
            if (app::Tab* tab = ActiveTab(*s)) {
                if (!tab->IsSelected(hit.index)) tab->SelectOnly(hit.index);
                POINT point{ mx, my };
                ClientToScreen(hwnd, &point);
                ShowItemContextMenu(*s, point);
            }
        } else if (hit.region == ui::HitTestResult::PaneEmptyNewFolder) {
            CreateNewItem(*s, true);
        } else if (hit.region == ui::HitTestResult::PaneEmptyRetry) {
            RefreshActiveTab(*s, RefreshReason::Explicit);
        } else if (hit.region == ui::HitTestResult::DetailsOpen) {
            OpenSelected(*s);
        } else if (hit.region == ui::HitTestResult::DetailsStar) {
            const std::wstring p = SelectedFullPath(*s);
            if (!p.empty()) ToggleStarred(*s, p, vm.details.is_dir
                ? app::PlaceItemKind::Folder : app::PlaceItemKind::File);
        } else if (hit.region == ui::HitTestResult::DetailsMore) {
            if (EnsureMenu(*s)) {
                std::vector<ui::FluentMenuItem> items;
                ui::FluentMenuItem terminal;
                terminal.command = app::CmdOpenTerminal;
                terminal.text = l10n::Get(l10n::StringId::OpenInTerminal);
                terminal.glyph = L"\xE756";
                items.push_back(std::move(terminal));
                if (vm.details.is_dir) {
                    ui::FluentMenuItem size;
                    size.command = app::CmdDetailsComputeSize;
                    size.text = l10n::Get(l10n::StringId::ComputeSize);
                    size.glyph = L"\xE8EF";
                    items.push_back(std::move(size));
                }
                ui::FluentMenuItem props;
                props.command = app::CmdProperties;
                props.text = l10n::Get(l10n::StringId::Properties);
                props.glyph = ui::command_icons::kPropertiesGlyph;
                props.separator_after = true;
                items.push_back(std::move(props));
                ui::FluentMenuItem shell;
                shell.command = app::CmdDetailsShellMenu;
                shell.text = l10n::Get(l10n::StringId::SystemMenu);
                shell.glyph = L"\xE712";
                items.push_back(std::move(shell));
                POINT point{ mx, my };
                ClientToScreen(hwnd, &point);
                const int cmd = s->menu->TrackPopup(point, std::move(items));
                if (cmd == app::CmdOpenTerminal) {
                    std::wstring p = vm.details.path;
                    if (fs::IsVirtualPath(p)) p.clear();
                    else if (!p.empty() && !vm.details.is_dir) p = fs::ParentPath(p);
                    if (!p.empty()) s->ops.OpenTerminal(ClipboardPath(p));
                } else if (cmd == app::CmdDetailsComputeSize) {
                    if (!vm.details.path.empty()) s->folderSizes.Calculate(vm.details.path);
                    InvalidateRect(hwnd, nullptr, FALSE);
                } else if (cmd == app::CmdProperties) {
                    DispatchMenuCommand(*s, app::CmdProperties);
                } else if (cmd == app::CmdDetailsShellMenu) {
                    ShowItemContextMenu(*s, point);
                }
            }
        } else if (hit.region == ui::HitTestResult::DetailsNewTab) {
            if (!vm.details.path.empty()) {
                const std::wstring target = vm.details.path;
                if (vm.details.is_dir) {
                    NewTab(*s, target);
                } else {
                    NewTab(*s, fs::ParentPath(target));
                    if (app::Tab* tab = ActiveTab(*s)) {
                        std::wstring leaf = pulse::path::StripExtendedPathPrefix(target);
                        const auto slash = leaf.find_last_of(L"\\/");
                        if (slash != std::wstring::npos) leaf = leaf.substr(slash + 1);
                        tab->pending_selected_name = leaf;
                        tab->pending_selected_names = { leaf };
                    }
                }
            }
        } else if (hit.region == ui::HitTestResult::DetailsCopyPath) {
            if (!vm.details.path.empty())
                ops::WriteClipboardText(ClipboardPath(vm.details.path));
        } else if (hit.region == ui::HitTestResult::DetailsSection) {
            if (hit.index >= 0 && hit.index < 32) {
                s->detailsCollapsedMask ^= (1u << hit.index);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        } else if (hit.region == ui::HitTestResult::DetailsAttrToggle) {
            if (hit.index == 2) {
                DispatchMenuCommand(*s, app::CmdProperties);
            } else if (!vm.details.path.empty() &&
                       (hit.index == 0 || hit.index == 1)) {
                const DWORD flag = hit.index == 0 ? FILE_ATTRIBUTE_READONLY
                                                  : FILE_ATTRIBUTE_HIDDEN;
                QueueDetailsAttributeToggle(*s, vm.details.path, flag);
            }
        } else if (hit.region == ui::HitTestResult::DetailsSecurityChange) {
            DispatchMenuCommand(*s, app::CmdProperties);
        } else if (hit.region == ui::HitTestResult::DetailsRename) {
            ShowRenameOverlay(*s);
        } else if (hit.region == ui::HitTestResult::DetailsTagAdd) {
            POINT point{ mx, my };
            ClientToScreen(hwnd, &point);
            ShowTagPicker(*s, point);
        } else if (hit.region == ui::HitTestResult::DetailsPresetTag) {
            if (hit.index >= 0 && hit.index < static_cast<int>(s->places.tags.size()) &&
                !vm.details.path.empty()) {
                const bool assigned = s->places.PathHasTag(vm.details.path, hit.index);
                std::vector<app::TagAdsUpdate> ads_updates;
                s->places.SetTaggedBatch(hit.index, { vm.details.path }, !assigned,
                                         &ads_updates);
                QueueTagAds(*s, std::move(ads_updates));
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        } else if (hit.region == ui::HitTestResult::SplitButton) {
            ShowSplitDropdown(*s, hit.pane_index);
        } else if (hit.region == ui::HitTestResult::DetailsToggle) {
            ToggleDetailsPanel(*s);
            InvalidateRect(hwnd, nullptr, FALSE);
        } else if (hit.region == ui::HitTestResult::PaneMediumIcons) {
            SetViewMode(*s, ui::ViewMode::MediumIcons);
        } else if (hit.region == ui::HitTestResult::PaneDetails) {
            SetViewMode(*s, ui::ViewMode::Details);
        } else if (hit.region == ui::HitTestResult::ToolbarSort) {
            ShowSortDropdown(*s);
        } else if (hit.region == ui::HitTestResult::ToolbarGroup) {
            ShowGroupDropdown(*s);
        } else if (hit.region == ui::HitTestResult::ToolbarMore) {
            ShowToolbarMore(*s);
        } else if (hit.region == ui::HitTestResult::OperationCenter) {
            ToggleOperationCenter(*s);
        } else if (hit.region == ui::HitTestResult::PaneViewButton) {
            ShowViewDropdown(*s, hit.pane_index);
        } else if (hit.region == ui::HitTestResult::FilterBox) {
            ShowFilterEditor(*s);
        } else if (hit.region == ui::HitTestResult::FilterClear) {
            ClearPaneFilter(*s);
        } else if (hit.region == ui::HitTestResult::AddressSearch) {
            ShowAddressSearch(*s);
        } else if (hit.region == ui::HitTestResult::AddressSearchScope) {
            if (!s->addressSearching) ShowAddressSearch(*s);
            ShowAddressSearchScope(*s);
        } else if (hit.region == ui::HitTestResult::AddressSearchMode ||
                   hit.region == ui::HitTestResult::AddressSearchContent) {
            SwitchAddressSearchMode(*s, hit.region == ui::HitTestResult::AddressSearchContent);
        } else if (hit.region == ui::HitTestResult::AddressSearchOptions) {
            if (!s->addressSearching) ShowAddressSearch(*s);
            ShowSearchOptions(*s);
        } else if (hit.region == ui::HitTestResult::ContentIndexManage) {
            ShowSearchOptions(*s, true);
        } else if (hit.region == ui::HitTestResult::NetworkSearchAdd) {
            s->settings.AddNetworkPath(hit.path);
        } else if (hit.region == ui::HitTestResult::AddressSearchClear) {
            if (!s->addressSearching) ShowAddressSearch(*s);
            SetWindowTextW(s->hwndAddressEdit, L"");
            SetForegroundWindow(GetAncestor(s->hwndAddressEdit, GA_ROOT));
            SetFocus(s->hwndAddressEdit);

        } else if (hit.region == ui::HitTestResult::AddressSearchClose) {
            ExitAddressSearch(*s);
        } else if (hit.region == ui::HitTestResult::AddressSearchInput) {
            if (!s->addressSearching) ShowAddressSearch(*s);
            else SetFocus(s->hwndAddressEdit);
        } else if (hit.region == ui::HitTestResult::AddressBar) {
            if (s->addressSearching) {
                SetForegroundWindow(GetAncestor(s->hwndAddressEdit, GA_ROOT));
                SetFocus(s->hwndAddressEdit);
            }
            else ShowOmnibar(*s, OmnibarMode::Path);
        } else if (hit.region == ui::HitTestResult::SearchFilter) {
            POINT corners[] = {
                {static_cast<LONG>(std::lround(hit.control_bounds.left)),
                 static_cast<LONG>(std::lround(hit.control_bounds.top))},
                {static_cast<LONG>(std::lround(hit.control_bounds.right)),
                 static_cast<LONG>(std::lround(hit.control_bounds.bottom))}};
            MapWindowPoints(hwnd, nullptr, corners, 2);
            ShowSearchFilterMenu(*s, hit.index,
                {corners[0].x, corners[0].y, corners[1].x, corners[1].y});
        } else if (hit.region == ui::HitTestResult::RecentFilter) {
            if (app::Tab* tab = ActiveTab(*s)) {
                const int filter = std::clamp(hit.index, 0, 2);
                if (tab->recent_filter != filter) {
                    tab->recent_filter = filter;
                    LoadVirtualView(*s, *tab, tab->current_path);
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
        } else if (hit.region == ui::HitTestResult::RecentClear) {
            ui::ConfirmDialogSpec spec;
            spec.title = l10n::Get(l10n::StringId::ClearRecentTitle);
            spec.message = l10n::Get(l10n::StringId::ClearRecentPrompt);
            spec.cancel_is_default = true;
            if (ui::ShowConfirmDialog(hwnd, spec, s->darkMode, s->accentColor) &&
                s->places.ClearRecent()) {
                RefreshRecentViews(*s);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        } else if (hit.region == ui::HitTestResult::ColumnHeader) {
            if (hit.index != -2) SortBy(*s, hit.column);
        } else if (hit.region == ui::HitTestResult::SidebarHeaderAction) {
            if (hit.sidebar_action == ui::SidebarAddAction::AddNetwork) {
                ShowConnectServer(*s);
            } else if (hit.sidebar_action == ui::SidebarAddAction::CreateTag) {
                POINT point{ mx, my };
                ClientToScreen(hwnd, &point);
                ShowCreateTagPicker(*s, point);
            }
        } else if (hit.region == ui::HitTestResult::SidebarHeader) {
            // Arm the header drag; a release without movement still folds the
            // section, which keeps the header behaving like a plain toggle.
            if (hit.index >= 0 && hit.index < static_cast<int>(vm.sidebar.size())) {
                s->groupDragPending = true;
                s->groupDragActive = false;
                s->groupDragId = vm.sidebar[static_cast<size_t>(hit.index)].id;
                s->groupDragStartPt = POINT{ mx, my };
                s->groupDragToIndex = -1;
                s->groupGapVisible = false;
                s->groupGapLineY = 0.0f;
                SetCapture(hwnd);
            }
        } else if (hit.region == ui::HitTestResult::SidebarItemExpand) {
            if (hit.path == app::MakeStarredPath()) {
                s->starredExpanded = !s->starredExpanded;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        } else if (hit.region == ui::HitTestResult::SidebarItem) {
            // A section whose rows are the section itself (the starred root, the
            // OneDrive accounts) has no header to grab: dragging a row moves the
            // whole section, and a plain click still navigates on release.
            const bool headerless_row =
                hit.sidebar_section == static_cast<int>(app::SidebarSectionId::Cloud) ||
                (hit.sidebar_section == static_cast<int>(app::SidebarSectionId::Starred) &&
                 hit.path == app::MakeStarredPath());
            const app::StarredItem* starred = s->places.FindStarred(hit.path);
            const bool in_starred =
                hit.sidebar_section == static_cast<int>(app::SidebarSectionId::Starred);
            if (headerless_row) {
                s->groupDragPending = true;
                s->groupDragActive = false;
                s->groupDragId = hit.sidebar_section;
                s->groupDragPath = hit.path;
                s->groupDragStartPt = POINT{ mx, my };
                s->groupDragToIndex = -1;
                s->groupGapVisible = false;
                s->groupGapLineY = 0.0f;
                SetCapture(hwnd);
            } else if (in_starred && starred && starred->kind == app::PlaceItemKind::Folder) {
                // A starred folder nested under the root row: reorder inside the
                // starred list (only when the row really is in that section).
                s->starDragPending = true;
                s->starDragActive = false;
                s->starDragStartPt = POINT{ mx, my };
                s->starDragPath = hit.path;
                const auto folders = s->places.StarredFolderPaths();
                const auto found = std::find_if(folders.begin(), folders.end(), [&](const auto& p) {
                    return _wcsicmp(p.c_str(), hit.path.c_str()) == 0;
                });
                s->starDragTarget = found == folders.end()
                    ? 0 : static_cast<size_t>(found - folders.begin());
                SetCapture(hwnd);
            } else if (hit.sidebar_section == static_cast<int>(app::SidebarSectionId::QuickAccess)) {
                // Every quick-access row can reorder; navigation waits for
                // the release so a press can become a drag.
                s->pinDragPending = true;
                s->pinDragActive = false;
                s->pinDragStartPt = POINT{ mx, my };
                s->pinDragPath = hit.path;
                s->pinDragRun = hit.index;
                s->pinDragToIndex = -1;
                s->pinGapVisible = false;
                s->pinGapLineY = 0.0f;
                SetCapture(hwnd);
            } else if (hit.path.starts_with(L"pulse:tag:") && s->places.CanEditTags()) {
                // Tags defer navigation to release; a press may become a reorder drag.
                s->tagDragPending = true;
                s->tagDragStartPt = POINT{ mx, my };
                s->tagDragPath = hit.path;
                std::wstring kind, rest;
                app::ParsePulsePath(hit.path, &kind, &rest);
                s->tagDragTag = s->places.FindTagIndex(s->places.ResolveTagRef(rest));
                SetCapture(hwnd);
            } else if (hit.path.starts_with(L"pulse:workspace:")) {
                std::wstring kind, rest;
                app::ParsePulsePath(hit.path, &kind, &rest);
                OpenWorkspace(*s, _wtoi(rest.c_str()));
            } else if (!hit.path.empty()) {
                NavigateTo(*s, hit.path);
            }
        } else if (hit.region == ui::HitTestResult::StatusBarCancelSearch) {
            if (auto* tab = ActiveTab(*s)) CancelActiveContentSearch(*s, *tab);
            InvalidateRect(hwnd, nullptr, FALSE);
        } else if (hit.region == ui::HitTestResult::StatusBarTask) {
            PinAndShowOperationWindow(*s);
        } else if (hit.region == ui::HitTestResult::StatusBar) {
            // Left/right status text is not a transfer control.
        } else if (!IsSettingsTab(ActiveTab(*s)) &&
                   (hit.region == ui::HitTestResult::Pane ||
                   (PointInList(*s, mx, my) && hit.region == ui::HitTestResult::None))) {
            app::Tab* tab = ActiveTab(*s);
            const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            const bool had_selection = tab && tab->SelectedCount() > 0;
            if (tab && !ctrl) tab->ClearSelection();
            BeginMarquee(*s, tab, POINT{mx, my}, MK_LBUTTON, ctrl);
            s->blankClickPane = s->pane;
            s->blankClickTab = s->appPrefs.blank_click_go_back && tab && !had_selection &&
                !IsAddressSearchResults(tab) && !ctrl && PointInList(*s, mx, my) &&
                (GetKeyState(VK_SHIFT) & 0x8000) == 0 &&
                (GetKeyState(VK_MENU) & 0x8000) == 0 ? tab : nullptr;
            s->blankClickGeneration = tab ? tab->view_generation : 0;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
}

LRESULT HandleLButtonDblClk(AppState* s, HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        if (!s) return DefWindowProcW(hwnd, msg, wParam, lParam);
        app::Tab* double_tab = ActiveTab(*s);
        const bool blank_double = s->blankDoubleTab && double_tab == s->blankDoubleTab &&
            s->pane == s->blankDoublePane && double_tab->view_generation == s->blankDoubleGeneration &&
            static_cast<DWORD>(GetMessageTime() - s->blankDoubleTime) <= GetDoubleClickTime() &&
            abs(GET_X_LPARAM(lParam) - s->blankDoublePoint.x) <= GetSystemMetrics(SM_CXDOUBLECLK) / 2 &&
            abs(GET_Y_LPARAM(lParam) - s->blankDoublePoint.y) <= GetSystemMetrics(SM_CYDOUBLECLK) / 2;
        s->blankDoubleTab = nullptr;
        s->blankClickTab = nullptr;
        int mx = GET_X_LPARAM(lParam);
        int my = GET_Y_LPARAM(lParam);
        CancelRenameClick(*s);
        s->dragPending = false;
        // Hit-test only: do not probe details (SHGetFileInfo) before OpenWith.
        ui::WindowViewModel vm = BuildVm(*s, false);
        D2D1_RECT_F rect = D2D1::RectF(0, 0, (float)s->compositor.Width(), (float)s->compositor.Height());
        ui::HitTestResult hit = s->renderer.HitTest(vm, rect, (float)mx, (float)my);
        // A rapid second press is delivered as DBLCLK rather than BUTTONDOWN.
        if (hit.region == ui::HitTestResult::TrayPrev || hit.region == ui::HitTestResult::TrayNext ||
            hit.region == ui::HitTestResult::NavBack || hit.region == ui::HitTestResult::NavForward ||
            hit.region == ui::HitTestResult::NavUp || hit.region == ui::HitTestResult::NavRefresh ||
            hit.region == ui::HitTestResult::NewButton || hit.region == ui::HitTestResult::FileGroupHeader ||
            hit.region == ui::HitTestResult::TabClose) {
            return HandleLButtonDown(s, hwnd, WM_LBUTTONDOWN, wParam, lParam);
        }
        if (ColumnStripSwallowDoubleClick(*s)) {
            s->stripClickTick = 0;
            return 0;
        }
        if ((hit.region == ui::HitTestResult::Pane || hit.region == ui::HitTestResult::None) &&
            PointInList(*s, mx, my) &&
            (hit.pane_index < 0 || PaneAtSlot(*s, hit.pane_index) == s->pane)) {
            HandleLButtonDown(s, hwnd, WM_LBUTTONDOWN, wParam, lParam);
            s->blankDoublePending = blank_double && s->blankClickTab != nullptr;
            return 0;
        }
        if (hit.region == ui::HitTestResult::ColumnStripDivider) {
            ResetColumnStripWidth(*s, hit);
            if (GetCapture() == hwnd) ReleaseCapture();
            return 0;
        }
        if (hit.region == ui::HitTestResult::DetailsPreview) {
            s->renderer.ToggleDetailsPreviewFit(static_cast<float>(mx), static_cast<float>(my));
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        if (hit.region == ui::HitTestResult::ColumnDivider) {
            // Double-click a column divider: both neighbours return to their
            // content-fitted widths.
            s->columnResizing = false;
            s->columnResizeIndex = -1;
            s->columnResizePane = -1;
            if (GetCapture() == hwnd) ReleaseCapture();
            app::Pane* fitPane = PaneAtSlot(*s, hit.pane_index);
            app::Tab* fitTab = fitPane ? fitPane->ActiveTab() : nullptr;
            if (fitTab && hit.pane_index >= 0 &&
                hit.pane_index < static_cast<int>(vm.pane_slots.size())) {
                if (fitTab->details_columns.configured &&
                    !vm.pane_slots[static_cast<size_t>(hit.pane_index)].pane.HasPathColumn()) {
                    auto configured = vm.pane_slots[static_cast<size_t>(hit.pane_index)].pane;
                    s->renderer.AutoFitConfiguredColumn(configured,
                        s->renderer.PaneBodyBounds(configured, vm.pane_slots[static_cast<size_t>(hit.pane_index)].rect), hit.index);
                    fitTab->details_columns = std::move(configured.details_columns);
                } else s->renderer.AutoFitColumnDivider(
                    s->renderer.PaneBodyBounds(vm.pane_slots[static_cast<size_t>(hit.pane_index)].pane,
                        vm.pane_slots[static_cast<size_t>(hit.pane_index)].rect),
                    fitTab->details_column_dividers,
                    vm.pane_slots[static_cast<size_t>(hit.pane_index)].pane.HasPathColumn(),
                    fitTab->PathColumnDividers(), hit.index,
                    vm.pane_slots[static_cast<size_t>(hit.pane_index)].pane.ShowStatusColumn());
                RememberFolderColumns(*s, *fitTab);
                if (s->renameIndex >= 0) LayoutRenameOverlay(*s);
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        if (hit.region == ui::HitTestResult::HomeCard && !hit.path.empty()) {
            if (auto* pane = PaneAtSlot(*s, hit.pane_index)) FocusPane(*s, pane);
            NavigateTo(*s, hit.path);
        } else if (hit.region == ui::HitTestResult::SidebarItem &&
            hit.path.starts_with(L"pulse:tag:")) {
            s->tagDragPending = false;
            s->tagDragActive = false;
            s->tagDragTag = -1;
            s->tagDragPath.clear();
            if (GetCapture() == hwnd) ReleaseCapture();
            std::wstring kind, rest;
            app::ParsePulsePath(hit.path, &kind, &rest);
            ShowTagRenameOverlay(*s, s->places.ResolveTagRef(rest));
        } else if (hit.region == ui::HitTestResult::Row && hit.index >= 0) {
            app::Tab* tab = ActiveTab(*s);
            if (tab) tab->SelectOnly(hit.index);
            OpenSelected(*s);
        } else if (hit.region == ui::HitTestResult::AddressBar ||
                   hit.region == ui::HitTestResult::BreadcrumbSegment) {
            ShowOmnibar(*s, OmnibarMode::Path);
        }
        return 0;
}

LRESULT HandleLButtonUp(AppState* s, HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        (void)msg;
        (void)wParam;
        if (s) {
            if (s->marqueeButton == MK_RBUTTON) return 0;
            if (EndSettingsPointer(*s, GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam))) return 0;
            if (SysCtxPreviewDragEnd(*s, GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)) ||
                PulseMenuPreviewDragEnd(*s, GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam))) return 0;
            if (s->trayDrag.pending || s->trayDrag.active) {
                ReleaseTrayDrag(*s, true);
                if (GetCapture() == hwnd) ReleaseCapture();
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (s->groupDragPending || s->groupDragActive) {
                const bool was_active = s->groupDragActive;
                const std::wstring path = s->groupDragPath;
                const int section = s->groupDragId;
                if (was_active) CommitSidebarGroupDrag(*s);
                ResetSidebarGroupDrag(*s);
                if (GetCapture() == hwnd) ReleaseCapture();
                if (!was_active) {
                    // A row of a header-less section navigates on release; a
                    // header folds its section (masks are keyed by id).
                    if (!path.empty()) NavigateTo(*s, path);
                    else if (section >= 0 && section < app::kSidebarSectionCount) {
                        s->sidebarCollapsedMask ^= 1u << section;
                        StartSidebarFold(*s, section);
                    }
                }
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (s->pinDragPending || s->pinDragActive) {
                const bool was_active = s->pinDragActive;
                const std::wstring path = s->pinDragPath;
                if (was_active && s->pinDragToIndex >= 0) {
                    const auto vm = BuildVm(*s, false);
                    const int group = app::SidebarSectionIndex(vm, static_cast<int>(app::SidebarSectionId::QuickAccess));
                    std::vector<std::wstring> rows;
                    if (group >= 0) {
                        for (const auto& item : vm.sidebar[static_cast<size_t>(group)].items)
                            rows.push_back(item.path);
                    }
                    s->places.ReorderQuickAccess(rows, path, static_cast<size_t>(s->pinDragToIndex));
                }
                ResetSidebarPinDrag(*s);
                if (GetCapture() == hwnd) ReleaseCapture();
                if (!was_active && !path.empty()) NavigateTo(*s, path);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (s->starDragPending || s->starDragActive) {
                const bool was_active = s->starDragActive;
                const std::wstring path = s->starDragPath;
                if (was_active && s->dropSidebar >= 0)
                    s->places.ReorderStarredFolder(path, s->starDragTarget);
                s->starDragPending = false;
                s->starDragActive = false;
                s->starDragPath.clear();
                s->dropSidebar = -1;
                if (GetCapture() == hwnd) ReleaseCapture();
                if (!was_active && !path.empty()) NavigateTo(*s, path);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (s->tagDragPending || s->tagDragActive) {
                const bool wasActive = s->tagDragActive;
                const std::wstring path = s->tagDragPath;
                if (wasActive && s->tagDragTag >= 0 &&
                    s->tagDragTag < static_cast<int>(s->places.tags.size())) {
                    // Slide the dragged tag home; duration scales with distance
                    // (250 ms per slot height, snap when < 50 ms), as in TabBar.
                    int cur = -1;
                    for (int p = 0; p < static_cast<int>(s->tagOrder.size()); ++p)
                        if (s->tagOrder[p] == s->tagDragTag) { cur = p; break; }
                    if (cur >= 0 && s->tagPitch > 0.0f) {
                        const float targetTop = s->tagFlowTop + cur * s->tagPitch;
                        const float dist = std::abs(s->tagDragFloatTop - targetTop);
                        const int raw = static_cast<int>(
                            dist * 250.0f / std::max(1.0f, s->tagSlotH));
                        // Snap tiny gaps; otherwise ease home (easeOutCubic via
                        // TickTagTransitions), fast enough to feel magnetic.
                        const int dur = raw < 120 ? 0 : std::clamp(raw, 160, 320);
                        if (dur > 0) {
                            const std::wstring label =
                                s->places.tags[static_cast<size_t>(s->tagDragTag)].name;
                            const float start =
                                (s->tagDragFloatTop - targetTop) / s->tagPitch;
                            s->tagTracks[label] = AppState::TagTrack{
                                start, dur, std::chrono::steady_clock::now() };
                            s->tagOffsets[label] = start;
                        }
                    }
                }
                if (wasActive && s->places.CanEditTags() && s->tagOrder.size() == s->places.tags.size() &&
                    !s->tagOrder.empty()) {
                    bool changed = false;
                    for (size_t i = 0; i < s->tagOrder.size(); ++i)
                        if (s->tagOrder[i] != static_cast<int>(i)) { changed = true; break; }
                    if (changed) {
                        std::vector<app::ColorTag> reordered;
                        reordered.reserve(s->places.tags.size());
                        for (int idx : s->tagOrder)
                            if (idx >= 0 && idx < static_cast<int>(s->places.tags.size()))
                                reordered.push_back(s->places.tags[static_cast<size_t>(idx)]);
                        if (reordered.size() == s->places.tags.size()) {
                            s->places.tags = std::move(reordered);
                            s->places.TagsReordered();
                        }
                    }
                }
                s->tagDragPending = false;
                s->tagDragActive = false;
                s->tagDragTag = -1;
                s->tagDragPath.clear();
                s->tagOrder.clear();
                s->tagGapVisible = false;
                s->tagGapFrom = s->tagGapTo = s->tagGapLineY = 0.0f;
                if (GetCapture() == hwnd) ReleaseCapture();
                if (!wasActive && !path.empty()) NavigateTo(*s, path); // plain click
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (s->paneDragPending || s->paneDragging) {
                if (s->paneDragging && s->paneDragLayoutIndex >= 0 &&
                    s->paneDragPaneIndex >= 0) {
                    POINT screen{};
                    if (GetCursorPos(&screen)) TryTransferPaneAtScreenPoint(*s,
                        static_cast<size_t>(s->paneDragLayoutIndex),
                        static_cast<size_t>(s->paneDragPaneIndex), screen);
                } else if (GetCapture() == hwnd && s->paneDragLayoutIndex == static_cast<int>(s->window_tabs.active) &&
                           (GetKeyState(VK_CONTROL) & 0x8000) == 0) {
                    const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                    if (std::abs(point.x - s->paneDragStartPt.x) + std::abs(point.y - s->paneDragStartPt.y) <
                        GetSystemMetrics(SM_CXDRAG)) {
                        const auto vm = BuildVm(*s, false);
                        const auto bounds = D2D1::RectF(0, 0, static_cast<float>(s->compositor.Width()),
                            static_cast<float>(s->compositor.Height()));
                        const auto hit = s->renderer.HitTest(vm, bounds, static_cast<float>(point.x), static_cast<float>(point.y));
                        if (hit.region == ui::HitTestResult::PaneHeader && hit.pane_index == s->paneDragPaneIndex) {
                            if (auto* tab = ActiveTab(*s)) tab->ClearSelection();
                        }
                    }
                }
                s->paneDragPending = false;
                s->paneDragging = false;
                s->paneDragLayoutIndex = s->paneDragPaneIndex = -1;
                if (GetCapture() == hwnd) ReleaseCapture();
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (s->tabDragPending || s->tabDragging) {
                const bool wasActive = s->tabDragging;
                if (wasActive && !s->tabDragFromChip && s->tabDragIndex >= 0) {
                    POINT screen{};
                    if (GetCursorPos(&screen) && TryTransferLayoutTabAtScreenPoint(
                            *s, static_cast<size_t>(s->tabDragIndex), screen)) {
                        s->tabDragPending = false;
                        s->tabDragging = false;
                        s->tabDragIndex = -1;
                        s->tabOrder.clear();
                        if (GetCapture() == hwnd) ReleaseCapture();
                        InvalidateRect(hwnd, nullptr, FALSE);
                        return 0;
                    }
                }
                if (wasActive && s->pane && s->tabDragIndex >= 0 &&
                    s->tabDragIndex < static_cast<int>(s->window_tabs.items.size())) {
                    int cur = -1;
                    for (int p = 0; p < static_cast<int>(s->tabOrder.size()); ++p)
                        if (s->tabOrder[p] == s->tabDragIndex) { cur = p; break; }
                    if (cur >= 0 && s->tabPitch > 0.0f) {
                        // Collapsed chip drag: the drop target is the chip's
                        // new rest rect, and the settle animation runs on the
                        // px chip channel (hidden members can't carry it).
                        const bool chipDrop = s->tabDragFromChip && s->tabDragBlockW > 0.0f;
                        float targetLeft = s->tabFlowLeft + static_cast<float>(cur) * s->tabPitch;
                        {
                            ui::WindowViewModel vmDrop = BuildVm(*s);
                            const float wwDrop = static_cast<float>(s->compositor.Width());
                            if (chipDrop) {
                                for (int gi = 0;
                                     gi < static_cast<int>(vmDrop.tab_groups.size()); ++gi) {
                                    if (vmDrop.tab_groups[static_cast<size_t>(gi)].id
                                            != s->tabDragGroupId)
                                        continue;
                                    D2D1_RECT_F chipRc{};
                                    if (s->renderer.TabGroupChipRect(vmDrop, wwDrop, gi, &chipRc))
                                        targetLeft = chipRc.left;
                                    break;
                                }
                            } else {
                                D2D1_RECT_F curRc{};
                                if (s->renderer.TabItemRect(vmDrop, wwDrop, cur, &curRc))
                                    targetLeft = curRc.left;
                            }
                        }
                        const float dist = std::abs(s->tabDragFloatLeft - targetLeft);
                        // chipDrop: tabSlotW holds the chip width, so scale the
                        // duration by the uniform tab pitch instead.
                        const float durSlot = chipDrop ? s->tabPitch : s->tabSlotW;
                        const int dur = static_cast<int>(
                            dist * 250.0f / std::max(1.0f, durSlot));
                        if (dur >= 50) {
                            if (chipDrop) {
                                const float start = s->tabDragFloatLeft - targetLeft; // px
                                s->chipTracks[s->tabDragGroupId] = AppState::TabTrack{
                                    start, dur, std::chrono::steady_clock::now() };
                                s->chipOffsets[s->tabDragGroupId] = start;
                            } else {
                                const app::LayoutTab* key =
                                    s->window_tabs.items[static_cast<size_t>(s->tabDragIndex)].get();
                                const float start = (s->tabDragFloatLeft - targetLeft) / s->tabPitch;
                                s->tabTracks[key] = AppState::TabTrack{
                                    start, dur, std::chrono::steady_clock::now() };
                                s->tabOffsets[key] = start;
                            }
                        }
                    }
                    if (s->tabOrder.size() == s->window_tabs.items.size() && !s->tabOrder.empty()) {
                        bool changed = false;
                        for (size_t i = 0; i < s->tabOrder.size(); ++i)
                            if (s->tabOrder[i] != static_cast<int>(i)) { changed = true; break; }
                        if (changed) {
                            std::vector<std::unique_ptr<app::LayoutTab>> reordered;
                            reordered.reserve(s->window_tabs.items.size());
                            size_t newActive = s->window_tabs.active;
                            for (int i = 0; i < static_cast<int>(s->tabOrder.size()); ++i) {
                                if (s->tabOrder[static_cast<size_t>(i)] ==
                                    static_cast<int>(s->window_tabs.active))
                                    newActive = static_cast<size_t>(i);
                            }
                            for (int idx : s->tabOrder) {
                                if (idx >= 0 && idx < static_cast<int>(s->window_tabs.items.size()))
                                    reordered.push_back(
                                        std::move(s->window_tabs.items[static_cast<size_t>(idx)]));
                            }
                            if (reordered.size() == s->window_tabs.items.size()) {
                                s->window_tabs.items = std::move(reordered);
                                s->window_tabs.active = newActive;
                            }
                        }
                    }
                    // A free tab dropped inside a same-group run (or against
                    // its end) joins it. Group members remain grouped; crossing
                    // a free tab moves that tab across the whole group above.
                    if (!s->tabDragFromChip && cur >= 0 && cur < static_cast<int>(s->window_tabs.items.size())) {
                        app::LayoutTab* moved = s->window_tabs.items[static_cast<size_t>(cur)].get();
                        const int prevG = cur > 0
                            ? s->window_tabs.items[static_cast<size_t>(cur - 1)]->tab_group : 0;
                        const int nextG = cur + 1 < static_cast<int>(s->window_tabs.items.size())
                            ? s->window_tabs.items[static_cast<size_t>(cur + 1)]->tab_group : 0;
                        int joined = 0;
                        if (prevG != 0 && prevG == nextG) joined = prevG;
                        else if (moved->tab_group == 0) {
                            if (nextG == 0) joined = prevG;      // run's trailing edge
                            else if (prevG == 0) joined = nextG; // run's leading edge
                        }
                        if (joined != 0) moved->tab_group = joined;
                        if (moved->tab_group != 0) app::NormalizeGroupRuns(s->window_tabs);
                        // Groups with no members left disappear.
                        auto& groups = s->window_tabs.tab_groups;
                        for (auto git = groups.begin(); git != groups.end();) {
                            bool used = false;
                            for (const auto& t : s->window_tabs.items)
                                if (t->tab_group == git->id) { used = true; break; }
                            if (used) ++git; else git = groups.erase(git);
                        }
                    }
                }
                // Plain chip click (press without drag): toggle collapse.
                if (s->tabDragFromChip && !wasActive && s->tabDragGroupId != 0) {
                    s->tabs.ToggleGroupCollapse(s->window_tabs, s->tabDragGroupId);
                    BindCurrentLayout(*s);
                }
                s->tabDragPending = false;
                s->tabDragging = false;
                s->tabDragIndex = -1;
                s->tabDragRunPos = 0;
                s->tabDragRunLen = 1;
                s->tabDragFromChip = false;
                s->tabDragGroupId = 0;
                s->tabDragSlots = 1.0f;
                s->tabOrder.clear();
                if (GetCapture() == hwnd) ReleaseCapture();
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (s->marqueeActive || s->marqueePending) {
                const int mx = GET_X_LPARAM(lParam);
                const int my = GET_Y_LPARAM(lParam);
                app::Tab* tab = ActiveTab(*s);
                app::BlankPaneClickRelease click;
                click.pending = s->marqueePending;
                click.marquee_active = s->marqueeActive;
                click.owns_capture = GetCapture() == hwnd;
                // Stored pointers are identity tokens only; dereference the live active tab.
                click.same_context = s->pane == s->blankClickPane &&
                    tab && tab == s->blankClickTab &&
                    tab->view_generation == s->blankClickGeneration;
                click.modified = (GetKeyState(VK_CONTROL) & 0x8000) != 0 ||
                    (GetKeyState(VK_SHIFT) & 0x8000) != 0 ||
                    (GetKeyState(VK_MENU) & 0x8000) != 0;
                click.delta_x = mx - s->marqueeStart.x;
                click.delta_y = my - s->marqueeStart.y;
                click.drag_width = GetSystemMetrics(SM_CXDRAG);
                click.drag_height = GetSystemMetrics(SM_CYDRAG);
                click.blank_list_hit = PointInList(*s, mx, my);
                bool goBack = s->appPrefs.blank_click_go_back &&
                    !IsAddressSearchResults(tab) && app::IsBlankPaneBackClick(click);
                if (goBack) {
                    const ui::WindowViewModel vm = BuildVm(*s, false);
                    const D2D1_RECT_F rect = D2D1::RectF(
                        0, 0, static_cast<float>(s->compositor.Width()),
                        static_cast<float>(s->compositor.Height()));
                    const ui::HitTestResult hit = s->renderer.HitTest(
                        vm, rect, static_cast<float>(mx), static_cast<float>(my));
                    goBack = (hit.region == ui::HitTestResult::Pane ||
                              hit.region == ui::HitTestResult::None) &&
                        (hit.pane_index < 0 || PaneAtSlot(*s, hit.pane_index) == s->pane);
                }
                const bool double_click = s->blankDoublePending;
                s->blankDoublePending = false;
                s->blankDoubleTab = goBack && !double_click ? tab : nullptr;
                s->blankDoublePane = s->pane;
                s->blankDoubleGeneration = tab ? tab->view_generation : 0;
                s->blankDoubleTime = static_cast<DWORD>(GetMessageTime());
                s->blankDoublePoint = s->marqueeStart;
                goBack = goBack && double_click;
                if (s->marqueeActive) UpdateMarquee(*s, POINT{mx, my});
                ResetMarquee(*s);
                if (goBack) {
                    if (tab->CanGoBack()) {
                        GoBack(*s);
                    } else if (!fs::IsVirtualPath(tab->current_path)) {
                        const std::wstring current = fs::NormalizePath(tab->current_path);
                        const std::wstring parent = fs::ParentPath(current);
                        if (!parent.empty() && _wcsicmp(parent.c_str(), current.c_str()) != 0)
                            GoUp(*s);
                    }
                }
            } else if (s->clickCollapseIndex >= 0) {
                FinishListRowClick(*s);
            }
            if (s->renameClickCandidate && s->renameClickDue == 0) {
                const int mx = GET_X_LPARAM(lParam);
                const int my = GET_Y_LPARAM(lParam);
                ui::WindowViewModel vm = BuildVm(*s, false);
                D2D1_RECT_F rect = D2D1::RectF(
                    0, 0, static_cast<float>(s->compositor.Width()),
                    static_cast<float>(s->compositor.Height()));
                const ui::HitTestResult hit = s->renderer.HitTest(
                    vm, rect, static_cast<float>(mx), static_cast<float>(my));
                app::Tab* tab = ActiveTab(*s);
                const bool valid = s->pane == s->renameClickPane &&
                    tab == s->renameClickTab && tab && tab->SelectedCount() == 1 &&
                    tab->selected_index == s->renameClickIndex &&
                    hit.index == s->renameClickIndex &&
                    PointInHitItemName(*s, vm, hit, static_cast<float>(mx), static_cast<float>(my));
                if (valid) {
                    // Double-click recognition starts on press, not release.
                    s->renameClickDue = s->renameClickStarted + GetDoubleClickTime();
                } else {
                    CancelRenameClick(*s);
                }
            }
            s->clickCollapseIndex = -1;
            s->dragPending = false;
            s->scrollbarDragging = false;
            s->scrollbarHorizontal = false;
            s->scrollbarSidebar = false;
            s->splitterDragging = false;
            EndDetailsPanelResize(*s);
            SaveResizedColumns(*s);
            s->columnResizing = false;
            s->columnResizeIndex = -1;
            s->columnResizePane = -1;
            EndColumnStripResize(*s);
            s->splitterDragIndex = -1;
            s->tabDragPending = false;
            s->tabDragging = false;
            s->tabDragIndex = -1;
            if (GetCapture() == hwnd) ReleaseCapture();
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
}

LRESULT HandleCaptureChanged(AppState* s, HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        (void)msg;
        (void)wParam;
        (void)lParam;
        if (s) {
            if (EndDetailsPanelResize(*s)) InvalidateRect(hwnd, nullptr, FALSE);
            CancelSettingsPointer(*s);
            SysCtxPreviewDragCancel(*s);
            PulseMenuPreviewDragCancel(*s);
            s->paneDragPending = false;
            s->paneDragging = false;
            s->paneDragLayoutIndex = s->paneDragPaneIndex = -1;
            SaveResizedColumns(*s);
            s->columnResizing = false;
            s->columnResizeIndex = -1;
            s->columnResizePane = -1;
            if (s->trayDrag.pending || s->trayDrag.active) {
                // Capture lost mid-gesture: the card springs back home.
                ReleaseTrayDrag(*s, false);
            }
            EndColumnStripResize(*s);
            if (s->renameClickCandidate && s->renameClickDue == 0)
                CancelRenameClick(*s);
            if (s->starDragPending || s->starDragActive) {
                s->starDragPending = false;
                s->starDragActive = false;
                s->starDragPath.clear();
                s->dropSidebar = -1;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            if (s->groupDragPending || s->groupDragActive) {
                // Capture lost mid-gesture: cancel the reorder, keep the order.
                ResetSidebarGroupDrag(*s);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            if (s->pinDragPending || s->pinDragActive) {
                // Same for the pin reorder: abandon it, keep the stored order.
                ResetSidebarPinDrag(*s);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            if (s->tagDragPending || s->tagDragActive) {
                // Capture lost mid-gesture: cancel the reorder, keep places.tags.
                s->tagDragPending = false;
                s->tagDragActive = false;
                s->tagDragTag = -1;
                s->tagDragPath.clear();
                s->tagOrder.clear();
                s->tagGapVisible = false;
                s->tagGapFrom = s->tagGapTo = s->tagGapLineY = 0.0f;
                s->tagTracks.clear();
                s->tagOffsets.clear();
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            if (s->tabDragPending || s->tabDragging) {
                s->tabDragPending = false;
                s->tabDragging = false;
                s->tabDragIndex = -1;
                s->tabDragRunPos = 0;
                s->tabDragRunLen = 1;
                s->tabDragFromChip = false;
                s->tabDragGroupId = 0;
                s->tabDragSlots = 1.0f;
                s->tabOrder.clear();
                s->tabTracks.clear();
                s->tabOffsets.clear();
                s->chipTracks.clear();
                s->chipOffsets.clear();
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            if (s->marqueeActive) InvalidateRect(hwnd, nullptr, FALSE);
            CancelMarquee(*s);
            s->clickCollapseIndex = -1;
            s->dragPending = false;
            s->scrollbarDragging = false;
            s->scrollbarHorizontal = false;
            s->scrollbarSidebar = false;
            s->splitterDragging = false;
            s->splitterDragIndex = -1;
            s->tabDragPending = false;
            s->tabDragging = false;
            s->tabDragIndex = -1;
        }
        return 0;
}

LRESULT HandleRButtonDown(AppState* s, HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        if (!s) return DefWindowProcW(hwnd, msg, wParam, lParam);
        if (s->marqueeButton || (wParam & MK_LBUTTON)) return 0;
        s->rightMarqueeCancelled = false;
        s->nameSelectionCycle = {};
        if (s->filterEditing) HideFilterEditor(*s, true);
        s->blankClickTab = nullptr;
        CancelRenameClick(*s);
        // Prefetch the Explorer verbs for the menu that WM_RBUTTONUP will
        // open: pulse_shell builds the COM menu during the press + fade-in.
        int mx = GET_X_LPARAM(lParam);
        int my = GET_Y_LPARAM(lParam);
        ui::WindowViewModel vm = BuildVm(*s);
        D2D1_RECT_F rect = D2D1::RectF(0, 0, (float)s->compositor.Width(), (float)s->compositor.Height());
        ui::HitTestResult hit = s->renderer.HitTest(vm, rect, (float)mx, (float)my);
        app::Pane* pane = hit.pane_index >= 0 ? PaneAtSlot(*s, hit.pane_index) : s->pane;
        app::Tab* tab = pane ? pane->ActiveTab() : nullptr;
        const bool pane_hit = hit.pane_index >= 0;
        const bool home = pane_hit && !vm.pane_slots.empty()
            ? vm.pane_slots[static_cast<size_t>(hit.pane_index)].pane.is_home : vm.pane.is_home;
        if (tab && tab->snapshot && pane_hit && !GetCapture() && !IsSettingsTab(tab) && !home &&
            (hit.region == ui::HitTestResult::Row || hit.region == ui::HitTestResult::Pane ||
             hit.region == ui::HitTestResult::PaneHeader)) {
            FocusPane(*s, pane);
            if (hit.region == ui::HitTestResult::PaneHeader || PointInList(*s, mx, my)) {
                CancelScrollAnimation(*s);
                BeginMarquee(*s, tab, POINT{mx, my}, MK_RBUTTON, (wParam & MK_CONTROL) != 0);
            }
        }
        if (hit.region == ui::HitTestResult::Row && hit.index >= 0 && tab) {
            // Selection changes on WM_RBUTTONUP; predict what it will be.
            std::vector<std::wstring> paths;
            std::wstring ext;
            if (tab->IsSelected(hit.index) && !tab->content_results) {
                paths = SelectedFullPaths(*tab);
                ext = StaticVerbKey(*tab, tab->SelectedIndices());
            } else {
                std::wstring one = EntryFullPath(*tab, hit.index);
                if (!one.empty()) paths.push_back(std::move(one));
                ext = StaticVerbKey(*tab, { hit.index });
            }
            if (!paths.empty()) StartCtxQuery(*s, std::move(paths), false, ext);
        } else if (tab && !tab->current_path.empty() &&
                   !fs::IsVirtualPath(tab->current_path) &&
                   (hit.region == ui::HitTestResult::Pane ||
                    hit.region == ui::HitTestResult::PaneHeader ||
                    hit.region == ui::HitTestResult::None)) {
            D2D1_RECT_F content = s->renderer.ContentRect(rect.right, rect.bottom);
            if (hit.pane_index >= 0 ||
                (mx >= content.left && mx < content.right && my >= content.top && my < content.bottom)) {
                StartCtxQuery(*s, { tab->current_path }, true, ipc::kBackgroundVerbKey);
            }
        }
        return s->marqueeButton == MK_RBUTTON ? 0 : DefWindowProcW(hwnd, msg, wParam, lParam);
}

static void ShowPointerItemMenu(AppState& s, int index, POINT point) {
    const auto* tab = ActiveTab(s);
    std::wstring kind;
    if (index >= 0 && tab && app::ParsePulsePath(tab->current_path, &kind, nullptr) &&
        (kind == L"starred" || kind == L"recent")) {
        ShowCuratedItemMenu(s, EntryFullPath(*tab, index), kind == L"recent", point);
    } else {
        ShowItemContextMenu(s, point);
    }
}

LRESULT HandleRButtonUp(AppState* s, HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        if (!s) return DefWindowProcW(hwnd, msg, wParam, lParam);
        if (s->marqueeButton == MK_LBUTTON ||
            (s->marqueeButton == 0 && (wParam & MK_LBUTTON))) return 0;
        if (std::exchange(s->rightMarqueeCancelled, false)) return 0;
        int mx = GET_X_LPARAM(lParam);
        int my = GET_Y_LPARAM(lParam);
        POINT sp{mx, my};
        ClientToScreen(hwnd, &sp);
        if (s->marqueeButton == MK_RBUTTON) {
            auto* tab = ActiveTab(*s);
            if (GetCapture() != hwnd || !MatchesMarqueeTab(*s, tab)) {
                CancelMarquee(*s);
                s->rightMarqueeCancelled = false;
                if (GetCapture() == hwnd) ReleaseCapture();
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            UpdateMarquee(*s, POINT{mx, my});
            const bool dragged = s->marqueeActive;
            ResetMarquee(*s);
            if (GetCapture() == hwnd) ReleaseCapture();
            if (dragged) {
                InvalidateRect(hwnd, nullptr, FALSE);
                if (tab->SelectedCount() > 0)
                    ShowPointerItemMenu(*s, tab->SelectedCount() == 1 ? tab->selected_index : -1, sp);
                return 0;
            }
        }
        ui::WindowViewModel vm = BuildVm(*s);
        D2D1_RECT_F rect = D2D1::RectF(0, 0, (float)s->compositor.Width(), (float)s->compositor.Height());
        ui::HitTestResult hit = s->renderer.HitTest(vm, rect, (float)mx, (float)my);
        if (hit.pane_index >= 0) {
            if (app::Pane* p = PaneAtSlot(*s, hit.pane_index)) FocusPane(*s, p);
        }
        if (hit.region == ui::HitTestResult::ColumnHeader || hit.region == ui::HitTestResult::ColumnDivider) {
            ShowDetailsColumnsMenu(*s, sp, hit.pane_index);
            s->context_menu.Close();
            return 0;
        }
        if (my >= s->renderer.TitleBarHeight() + 44 * s->scale &&
            my < s->renderer.TitleBarHeight() + s->renderer.ToolbarHeight() &&
            mx >= s->renderer.EffectiveSidebarWidth(rect.right)) {
            s->context_menu.Close();
            const float width = rect.right;
            const float left = s->renderer.EffectiveSidebarWidth(width);
            const auto layout = ui::MakeToolbarLayout(width, s->scale, s->renderer.TitleBarHeight(),
                s->renderer.Margin(), s->renderer.NewButtonWidthPx(width-left < 600*s->scale),
                left, vm.pane.filter_expand, vm.archive_view, vm.pane.is_recycle, vm.toolbar_order);
            int command = 0;
            for (const auto& placed : layout.placed_commands)
                if (mx >= placed.bounds.left && mx < placed.bounds.right &&
                    my >= placed.bounds.top && my < placed.bounds.bottom) { command = placed.command; break; }
            ShowToolbarContextMenu(*s, sp, command);
            return 0;
        }
        bool shown = false;
        if (hit.region == ui::HitTestResult::TabGroup && hit.index >= 0 &&
            hit.index < static_cast<int>(vm.tab_groups.size())) {
            // Group chip right-click: the Edge-style editor bubble.
            if (s->pane && EnsureMenu(*s)) {
                s->tabs.ShowGroupMenu(s->window_tabs,
                    vm.tab_groups[static_cast<size_t>(hit.index)].id, sp, *s->menu);
                BindCurrentLayout(*s);
            }
            shown = true;
        } else if (hit.region == ui::HitTestResult::Tab && hit.index >= 0) {
            // Every tab gets the Edge-style tab menu; group editing lives on
            // the chip (right-click) and in the editor bubble.
            if (s->pane && EnsureMenu(*s)) {
                s->tabs.ShowTabMenu(s->window_tabs, hit.index, sp, *s->menu);
                BindCurrentLayout(*s);
            }
            shown = true;
        } else if (hit.region == ui::HitTestResult::BreadcrumbSegment && !hit.path.empty()) {
            ShowBreadcrumbMenu(*s, hit.path, sp);
            shown = true;
        } else if (hit.region == ui::HitTestResult::HomeCard && !hit.path.empty()) {
            if (hit.path == app::MakeRecyclePath()) ShowRecyclePlaceMenu(*s, sp);
            else ShowBreadcrumbMenu(*s, hit.path, sp);
            shown = true;
        } else if (hit.region == ui::HitTestResult::Row && hit.index >= 0) {
            app::Tab* tab = ActiveTab(*s);
            if (tab) {
                if (!tab->IsSelected(hit.index)) tab->SelectOnly(hit.index);
                else tab->selected_index = hit.index;
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            ShowPointerItemMenu(*s, hit.index, sp);
            shown = true;
        } else if ((hit.region == ui::HitTestResult::SidebarItem ||
                    hit.region == ui::HitTestResult::SidebarItemExpand) &&
                   hit.path == app::MakeStarredPath()) {
            ShowSidebarSectionMenu(*s, static_cast<int>(app::SidebarSectionId::Starred), sp);
            shown = true;
        } else if (hit.region == ui::HitTestResult::SidebarItem &&
                   hit.path.starts_with(L"pulse:tag:")) {
            std::wstring kind, rest;
            app::ParsePulsePath(hit.path, &kind, &rest);
            const app::TagId id = s->places.ResolveTagRef(rest);
            if (!id.empty()) ShowTagSidebarMenu(*s, id, sp);
            shown = true;
        } else if (hit.region == ui::HitTestResult::SidebarItem &&
                   hit.path == app::MakeRecyclePath()) {
            ShowRecyclePlaceMenu(*s, sp);
            shown = true;
        } else if (hit.region == ui::HitTestResult::SidebarItem) {
            if (hit.sidebar_section == static_cast<int>(app::SidebarSectionId::Drives) &&
                fs::IsOpticalDriveRoot(hit.path)) {
                ShowBreadcrumbMenu(*s, hit.path, sp);
                return 0;
            }
            if (ShowNetworkSidebarMenu(*s, hit.path, sp,
                hit.sidebar_section == static_cast<int>(app::SidebarSectionId::Networks))) {
                s->context_menu.Close();
                return 0;
            }
            if (ShowSidebarPinMenu(*s, hit.path, sp)) {
                s->context_menu.Close();
                return 0;
            }
            const app::StarredItem* starred = s->places.FindStarred(hit.path);
            const app::SidebarEntry* quick_access = QuickAccessEntryForPath(*s, hit.path);
            if ((starred && starred->kind == app::PlaceItemKind::Folder) || quick_access) {
                ShowCuratedItemMenu(*s, hit.path, false, sp);
                shown = true;
            }
        } else if (hit.region == ui::HitTestResult::SidebarHeader ||
                   hit.region == ui::HitTestResult::SidebarBlank) {
            // The menu must match what the cursor is over: a section header, or
            // the empty space inside a section, opens that section's own menu.
            // Only the space below every section opens the pane-wide menu.
            int section = -1;
            if (hit.index >= 0 && hit.index < static_cast<int>(vm.sidebar.size()))
                section = vm.sidebar[static_cast<size_t>(hit.index)].id;
            if (section >= 0) ShowSidebarSectionMenu(*s, section, sp);
            else ShowSidebarSectionsMenu(*s, sp);
            shown = true;
        } else if (!IsSettingsTab(ActiveTab(*s)) &&
                   (hit.region == ui::HitTestResult::Pane ||
                   hit.region == ui::HitTestResult::FileGroupHeader ||
                   hit.region == ui::HitTestResult::PaneHeader ||
                   hit.region == ui::HitTestResult::FilterBox ||
                   hit.region == ui::HitTestResult::ColumnHeader ||
                   hit.region == ui::HitTestResult::None)) {
            D2D1_RECT_F content = s->renderer.ContentRect(rect.right, rect.bottom);
            if (hit.pane_index >= 0 ||
                (mx >= content.left && mx < content.right && my >= content.top && my < content.bottom)) {
                ShowBackgroundContextMenu(*s, sp);
                shown = true;
            }
        }
        // The press may have prefetched a session for a menu that never
        // opened (released over the sidebar, drag, …): free the host thread.
        if (!shown) s->context_menu.Close();
        return 0;
}

LRESULT HandleMouseWheel(AppState* s, HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        if (!s) return DefWindowProcW(hwnd, msg, wParam, lParam);
        CancelSettingsPointer(*s);
        s->blankClickTab = nullptr;
        CancelRenameClick(*s);
        POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        ScreenToClient(hwnd, &pt);
        ui::WindowViewModel wheelVm = BuildVm(*s, false);
        D2D1_RECT_F wheelRect = D2D1::RectF(0, 0, (float)s->compositor.Width(), (float)s->compositor.Height());
        ui::HitTestResult wheelHit = s->renderer.HitTest(wheelVm, wheelRect, (float)pt.x, (float)pt.y);
        if (pt.x >= 0 && pt.x < wheelRect.right - 138.0f * s->scale &&
            pt.y >= 0 && pt.y < s->renderer.TitleBarHeight()) {
            const float steps = (msg == WM_MOUSEHWHEEL ? 1.0f : -1.0f) *
                static_cast<float>(GET_WHEEL_DELTA_WPARAM(wParam)) / WHEEL_DELTA;
            if (s->renderer.ScrollTabStrip(wheelVm, wheelRect.right, steps)) {
                ApplyHoverTarget(*s, s->renderer.HitTest(wheelVm, wheelRect,
                    static_cast<float>(pt.x), static_cast<float>(pt.y)));
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        if (HandleColumnStripWheel(*s, wheelVm, wheelHit, GET_WHEEL_DELTA_WPARAM(wParam), msg == WM_MOUSEHWHEEL)) return 0;
        const D2D1_RECT_F sidebarRc = s->renderer.SidebarRect(wheelRect.right, wheelRect.bottom);
        // Tray stack first: the panel lives inside the sidebar rect, so the
        // sidebar branch below would swallow every wheel event over it.
        // Wheel down sends the top card to the back, wheel up brings the
        // last one back on top (cyclic).
        if (msg == WM_MOUSEWHEEL && s->appPrefs.staging_tray_enabled && TrayItemTotalCount(s->tray) > 1) {
            const D2D1_RECT_F tray_rc = s->renderer.StagingTrayRect(
                wheelVm, wheelRect.right, wheelRect.bottom);
            if (pt.x >= tray_rc.left && pt.x < tray_rc.right &&
                pt.y >= tray_rc.top && pt.y < tray_rc.bottom) {
                const int wheel_delta = GET_WHEEL_DELTA_WPARAM(wParam);
                s->trayWheelAccum += wheel_delta;
                int steps = 0;
                while (s->trayWheelAccum <= -WHEEL_DELTA) { s->trayWheelAccum += WHEEL_DELTA; ++steps; }
                while (s->trayWheelAccum >= WHEEL_DELTA) { s->trayWheelAccum -= WHEEL_DELTA; --steps; }
                for (int k = 0; k < std::min(steps, 3); ++k) ThrowTrayTop(*s, -1.0f, -30.0f, -10.0f);
                for (int k = 0; k < std::min(-steps, 3); ++k) TrayStepBack(*s);
                return 0;
            }
        }
        if (pt.x >= sidebarRc.left && pt.x < sidebarRc.right &&
            pt.y >= sidebarRc.top && pt.y < sidebarRc.bottom &&
            s->renderer.EffectiveSidebarWidth(wheelRect.right) > 60.0f * s->scale) {
            const float max_scroll = s->renderer.SidebarMaxScroll(
                wheelVm, wheelRect.right, wheelRect.bottom);
            const float steps = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wParam)) /
                                static_cast<float>(WHEEL_DELTA);
            if (msg == WM_MOUSEHWHEEL) return 0;
            s->sidebarScrollMotion.ScrollBy(s->sidebarScroll, -steps * 48.0f * s->scale,
                max_scroll, sidebarRc.bottom - sidebarRc.top, ui::AnimationTimeMs(),
                s->renderer.MotionEnabled() && !s->shot_high_contrast);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        if (IsSettingsTab(ActiveTab(*s))) {
            if (msg == WM_MOUSEHWHEEL) return 0;
            const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
            StartSmoothScroll(*s, -static_cast<float>(delta) / WHEEL_DELTA * 72.0f * s->scale);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        const D2D1_RECT_F detailsRc = s->renderer.DetailsPanelRect(
            wheelRect.right, wheelRect.bottom);
        if (detailsRc.right > detailsRc.left && pt.x >= detailsRc.left &&
            pt.x < detailsRc.right && pt.y >= detailsRc.top && pt.y < detailsRc.bottom) {
            const float steps = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wParam)) /
                                static_cast<float>(WHEEL_DELTA);
            if (wheelVm.details.multi_count <= 1 && !wheelVm.details.is_dir &&
                wheelHit.region == ui::HitTestResult::DetailsPreview) {
                s->renderer.ScrollDetailsPreview(steps, static_cast<float>(pt.x),
                    static_cast<float>(pt.y), msg == WM_MOUSEHWHEEL);
            } else {
                const float visibleDip = (detailsRc.bottom - detailsRc.top) / s->scale;
                const float contentDip = s->renderer.DetailsContentHeightDip(
                    wheelVm, wheelRect.right, wheelRect.bottom);
                if (msg == WM_MOUSEHWHEEL) return 0;
                s->detailsScrollMotion.ScrollBy(s->detailsScroll, -steps * 48.0f,
                    std::max(0.0f, contentDip - visibleDip), visibleDip, ui::AnimationTimeMs(),
                    s->renderer.MotionEnabled() && !s->shot_high_contrast);
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        // Tray deck: wheel over the panel pages the icon window (handled above,
        // ahead of the sidebar branch that contains it).
        if (wheelHit.pane_index >= 0) {
            if (app::Pane* p = PaneAtSlot(*s, wheelHit.pane_index)) FocusPane(*s, p);
        }
        int delta = GET_WHEEL_DELTA_WPARAM(wParam);
        app::Tab* wheelTab = ActiveTab(*s);
        if (msg == WM_MOUSEWHEEL && (GET_KEYSTATE_WPARAM(wParam) & (MK_CONTROL | MK_SHIFT)) != 0) {
            if (wheelTab) {
                if (s->viewWheelTab != wheelTab) s->viewWheelAccum = 0;
                s->viewWheelTab = wheelTab;
                const int accumulated = s->viewWheelAccum + delta;
                const int steps = accumulated / WHEEL_DELTA;
                s->viewWheelAccum = accumulated % WHEEL_DELTA;
                if (steps) {
                    const int next = std::clamp(ui::ViewModeIndex(wheelTab->EffectiveViewMode()) - steps, 0, 7);
                    SetViewMode(*s, ui::ViewModeFromIndex(next), true);
                }
            }
            return 0;
        }
        s->viewWheelAccum = 0;
        s->viewWheelTab = nullptr;
        if (wheelTab && (wheelTab->EffectiveViewMode() == ui::ViewMode::List || msg == WM_MOUSEHWHEEL)) {
            if (s->keyboardScroll) CancelScrollAnimation(*s);
            ui::PaneViewModel pane;
            FillAppPaneViewModel(*s, pane, *s->pane);
            const float maxX = s->renderer.MaxScrollXForPane(pane, FocusedPaneRect(*s));
            const auto bounds = FocusedPaneRect(*s);
            StartHorizontalSmoothScroll(*s, (msg == WM_MOUSEHWHEEL ? 1.0f : -1.0f) *
                (static_cast<float>(delta) / WHEEL_DELTA) * 220.0f * s->scale,
                maxX, bounds.right - bounds.left, ui::AnimationTimeMs());
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        UINT wheelLines = 3;
        SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &wheelLines, 0);
        float distance = 0.0f;
        if (wheelLines == WHEEL_PAGESCROLL) {
            D2D1_RECT_F list = ListRect(*s);
            distance = (list.bottom - list.top) * 0.9f;
        } else {
            distance = s->renderer.RowHeight() * static_cast<float>(wheelLines);
        }
        StartSmoothScroll(*s,
            -(static_cast<float>(delta) / static_cast<float>(WHEEL_DELTA)) * distance);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
}

static bool SelectByInitial(AppState& s, app::Tab& tab, const ui::PaneViewModel& pane,
    wchar_t letter, const AppState::NameSelectionCycle& previous) {
    const int count = static_cast<int>(pane.EntryCount());
    if (count == 0) return false;
    int view = 0;
    if (previous.letter == letter && previous.tab_identity == tab.network_identity &&
        previous.view_generation == tab.view_generation && previous.selection_revision == tab.selection_revision) {
        const int next = pane.ViewIndex(tab.selected_index) + 1;
        if (next < count) view = next;
    }
    const auto lowercase = static_cast<wchar_t>(letter + (L'a' - L'A'));
    for (int scanned = 0; scanned < count; ++scanned) {
        const int source = pane.SourceIndex(view);
        const auto& name = (*pane.snapshot)[static_cast<size_t>(source)].name;
        if (!name.empty() && (name.front() == letter || name.front() == lowercase)) {
            tab.SelectOnly(source);
            s.nameSelectionCycle = {letter, tab.network_identity, tab.view_generation, tab.selection_revision};
            EnsureRowVisible(s, tab, source, true);
            return true;
        }
        if (++view == count) view = 0;
    }
    return false;
}

LRESULT HandleKeyDown(AppState* s, HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        if (!s) return DefWindowProcW(hwnd, msg, wParam, lParam);
        const auto previous_name_selection = std::exchange(s->nameSelectionCycle, {});
        if (HandleSettingsKey(*s, wParam, lParam)) return 0;
        if (wParam == VK_ESCAPE && (SysCtxPreviewDragCancel(*s) || PulseMenuPreviewDragCancel(*s))) return 0;
        if (wParam == VK_ESCAPE && CancelWindowTransferDrag(*s)) return 0;
        if (wParam == VK_ESCAPE && CancelSidebarReorder(*s)) return 0;
        if (wParam == VK_ESCAPE && s->marqueeButton == MK_RBUTTON) {
            CancelMarquee(*s);
            if (GetCapture() == hwnd) ReleaseCapture();
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        s->blankClickTab = nullptr;
        CancelRenameClick(*s);
        app::Tab* tab = ActiveTab(*s);
        if (!tab) return DefWindowProcW(hwnd, msg, wParam, lParam);
        ui::WindowViewModel vm = BuildVm(*s);
        bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
        bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        const HWND focused = GetFocus();
        const bool editing = focused && focused != hwnd && IsChild(hwnd, focused);
        if (!editing) {
            const int command = app::LookupCommandShortcut(static_cast<unsigned>(wParam), ctrl, shift, alt);
            if (command != app::CmdNone) {
                const auto dispatch = [command](AppState& state) {
                    if (app::IsCommandEnabled(command, BuildCommandContext(state)))
                        DispatchMenuCommand(state, command);
                };
                const bool needs_paths = command == app::CmdCut || command == app::CmdCopy ||
                    command == app::CmdCopyPath || command == app::CmdDelete || command == app::CmdProperties ||
                    command == app::CmdCopyToTarget || command == app::CmdMoveToTarget ||
                    command == app::CmdDisplayAlias;
                if (!needs_paths || !DeferContentSelection(*s, dispatch)) dispatch(*s);
                return 0;
            }
        }
        bool handled = true;

        if (app::IsTabShortcut(static_cast<UINT>(wParam), ctrl, shift, alt)) {
            const auto target = app::TabShortcutTarget(s->window_tabs, shift);
            if (target && *target != s->window_tabs.active) {
                CancelPendingListRowClick(*s);
                if (s->renameIndex >= 0) HideRenameOverlay(*s, false);
                if (!s->tagRenameId.empty()) HideTagRenameOverlay(*s, false);
                if (s->filterEditing) HideFilterEditor(*s, true);
                HideAddressEditor(*s, false);
                SetFocus(s->hwnd);
                SwitchTab(*s, *target);
            }
        } else if (ctrl && wParam == L'T') {
            NewTab(*s, NewTabPath(*s));
        } else if (ctrl && wParam == L'K') {
            if (shift) ShowOmnibar(*s, OmnibarMode::Mixed);
            else ShowAddressSearch(*s);
        } else if (ctrl && wParam == L'P') {
            ShowOmnibar(*s, OmnibarMode::Project);
        } else if (ctrl && shift && wParam >= L'1' && wParam <= L'7') {
            app::Tab* t = ActiveTab(*s);
            const int tag_index = static_cast<int>(wParam - L'1');
            if (t && tag_index < static_cast<int>(s->places.tags.size())) {
                const auto tag_id=s->places.tags[static_cast<size_t>(tag_index)].id;
                auto apply=[tag_id](AppState& v){if(auto* current=ActiveTab(v)) ToggleTagForSelection(v,tag_id,SelectedFullPaths(*current));};
                if(!DeferContentSelection(*s,apply)) apply(*s);
            }
        } else if (ctrl && wParam == L'F') {
            if (IsAddressSearchResults(tab)) ShowAddressSearch(*s);
            else ShowFilterEditor(*s);
        } else if (ctrl && wParam == L'D') {
            MarkTargetPane(*s);
        } else if (wParam == VK_F6) {
            CycleFocus(*s);
        } else if (ctrl && wParam == L'W') {
            CloseActiveTab(*s);
        } else if (ctrl && wParam == L'L') {
            ShowOmnibar(*s, OmnibarMode::Path);
        } else if (wParam == VK_F4) {
            ShowOmnibar(*s, OmnibarMode::Path);
        } else if (wParam == VK_DELETE && shift && !ctrl && !alt) {
            DeleteSelected(*s, true);
        } else if (wParam == VK_RETURN && !alt) {
            OpenSelected(*s);
        } else if (wParam == VK_BACK || (alt && wParam == VK_UP)) {
            GoUp(*s);
        } else if (alt && wParam == VK_LEFT) {
            GoBack(*s);
        } else if (alt && wParam == VK_RIGHT) {
            GoForward(*s);
        } else if (wParam == VK_F1) {
            s->appPrefs.show_status_performance = !s->appPrefs.show_status_performance;
            s->showFps = s->forceStatusPerformance || s->appPrefs.show_status_performance;
            s->appPrefs.Save();
            InvalidateRect(hwnd, nullptr, FALSE);
        } else if (wParam == VK_SPACE) {
            ToggleQuickPreview(*s);
        } else if (wParam == VK_ESCAPE) {
            s->contentSelectionAction.reset();
            if (tab->search_content_active || tab->search_awaiting_content || tab->search_live_generation) {
                CancelActiveContentSearch(*s, *tab);
                InvalidateRect(hwnd, nullptr, FALSE);
            } else {
                tab->ClearSelection();
                ResetMarquee(*s);
                s->clickCollapseIndex = -1;
            }
        } else if (vm.pane.file_group_positions && vm.pane.EntryCount() == 0 && (wParam == VK_UP || wParam == VK_DOWN ||
                   wParam == VK_PRIOR || wParam == VK_NEXT || wParam == VK_HOME || wParam == VK_END)) {
            const auto list = ListRect(*s);
            const float page = std::max(ui::kDateGroupHeaderDip * s->scale, list.bottom - list.top);
            const float step = wParam == VK_UP || wParam == VK_DOWN ? ui::kDateGroupHeaderDip * s->scale : page;
            if (wParam == VK_HOME || wParam == VK_END) {
                CancelScrollAnimation(*s);
                tab->scroll_y = s->scrollTargetY = wParam == VK_HOME ? 0.0f : MaxScrollForActivePane(*s);
            } else StartSmoothScroll(*s, (wParam == VK_UP || wParam == VK_PRIOR) ? -step : step);
        } else if (!shift && (wParam == VK_LEFT || wParam == VK_RIGHT) &&
                   HandleColumnArrowKey(*s, wParam == VK_RIGHT)) {
            CancelScrollAnimation(*s);
        } else if (wParam == VK_DOWN || wParam == VK_UP ||
                   wParam == VK_LEFT || wParam == VK_RIGHT) {
            const bool animate = wParam == VK_DOWN || wParam == VK_UP;
            if (!animate) CancelScrollAnimation(*s);
            {
                const int n = static_cast<int>(vm.pane.EntryCount());
                if (n > 0) {
                    int view = vm.pane.ViewIndex(tab->selected_index);
                    if (view < 0) view = 0;
                    const int dx = wParam == VK_LEFT ? -1 : (wParam == VK_RIGHT ? 1 : 0);
                    const int dy = wParam == VK_UP ? -1 : (wParam == VK_DOWN ? 1 : 0);
                    const int next = s->renderer.MoveViewIndex(vm.pane, FocusedPaneRect(*s),
                                                                view, dx, dy);
                    tab->MoveFocus(vm.pane.SourceIndex(next), shift);
                    EnsureRowVisible(*s, *tab, tab->selected_index, animate);
                }
            }
        } else if (wParam == VK_NEXT) {
            CancelScrollAnimation(*s);
            {
                const int n = static_cast<int>(vm.pane.EntryCount());
                const int page = s->renderer.PageDelta(vm.pane, FocusedPaneRect(*s));
                if (n > 0) {
                    int view = vm.pane.ViewIndex(tab->selected_index);
                    if (view < 0) view = 0;
                    const int next = std::min(n - 1, view + page);
                    tab->MoveFocus(vm.pane.SourceIndex(next), shift);
                    EnsureRowVisible(*s, *tab, tab->selected_index);
                }
            }
        } else if (wParam == VK_PRIOR) {
            CancelScrollAnimation(*s);
            {
                const int n = static_cast<int>(vm.pane.EntryCount());
                const int page = s->renderer.PageDelta(vm.pane, FocusedPaneRect(*s));
                if (n > 0) {
                    int view = vm.pane.ViewIndex(tab->selected_index);
                    if (view < 0) view = 0;
                    const int next = std::max(0, view - page);
                    tab->MoveFocus(vm.pane.SourceIndex(next), shift);
                    EnsureRowVisible(*s, *tab, tab->selected_index);
                }
            }
        } else if (wParam == VK_HOME) {
            CancelScrollAnimation(*s);
            if (vm.pane.EntryCount() > 0) {
                tab->MoveFocus(vm.pane.SourceIndex(0), shift);
                tab->scroll_y = 0;
            }
        } else if (wParam == VK_END) {
            CancelScrollAnimation(*s);
            if (vm.pane.EntryCount() > 0) {
                tab->MoveFocus(vm.pane.SourceIndex(static_cast<int>(vm.pane.EntryCount()) - 1), shift);
                EnsureRowVisible(*s, *tab, tab->selected_index);
                s->scrollTargetY = tab->scroll_y;
                MaybePrefetchSearchPage(*s);
            }
        } else if (msg == WM_KEYDOWN && wParam >= L'A' && wParam <= L'Z' &&
                   !ctrl && !alt && !shift && focused == hwnd &&
                   GetKeyState(VK_LWIN) >= 0 && GetKeyState(VK_RWIN) >= 0 &&
                   !s->addressEditing && !s->filterEditing && !vm.settings_open &&
                   !vm.pane.is_home && vm.pane.snapshot && !vm.pane.content_results) {
            handled = SelectByInitial(*s, *tab, vm.pane, static_cast<wchar_t>(wParam), previous_name_selection);
        } else {
            handled = false;
        }

        if (handled) {
            ClampScroll(*s);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace pulse

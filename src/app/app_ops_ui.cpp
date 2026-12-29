// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

// app_ops_ui.cpp — extracted from app_main.cpp.
#include "app_ops_ui.h"
#include "app_commands.h"
#include "app_hosted_edit.h"
#include "app_input.h"
#include "app_navigation.h"
#include "drive_label_rename.h"
#include "link_creation_tool.h"
#include "locked_operation_prompt.h"
#include "permission_operation_prompt.h"
#include "../ui/lumatext_renderer.h"
#include "../ui/fluent_menu.h"
#include "../ui/drag_drop.h"
#include "../ui/file_operation_dialog.h"
#include "../ui/file_conflict_prompt.h"
#include "../ui/batch_rename_dialog.h"
#include "../ui/quick_preview_window.h"
#include "../ui/typography.h"
#include "../ui/color_picker.h"
#include "../common/localization.h"
#include "../common/text_format.h"
#include "../common/path_utils.h"
#include "../common/diagnostics_exporter.h"
#include "snapshot_patch.h"
#include "entry_sort.h"
#include "session.h"
#include "context_menu.h"
#include "batch_rename.h"
#include "link_resolve.h"
#include "resource.h"
#include "../ops/clipboard.h"
#include "clipboard_paste_choice.h"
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
#include <thread>
#include <unordered_set>

using namespace pulse;

namespace pulse {
void HandleOperationNotification(AppState& s, HWND hwnd) {
    for (const auto& error : s.ops.DrainShellLaunchErrors())
        s.notification_toast.ShowError(hwnd, l10n::Get(l10n::StringId::Open), error);
    UpdateOperationWindow(s, !s.exit_requested && !s.lockedOperationPromptActive &&
        !s.permissionOperationPromptActive);
    const ops::OpStatus st = s.ops.Status();
    auto menu_invokes = s.ops.TakeCtxInvokeDone();
    if (menu_invokes.finished) {
        if (!menu_invokes.errors.empty()) {
            s.notification_toast.ShowError(hwnd, l10n::Get(l10n::StringId::ShellContextInvokeFailed),
                std::move(menu_invokes.errors));
        }
        if (app::Tab* tab = ActiveTab(s)) {
            s.store.MarkDirty(tab->current_path);
            if (!menu_invokes.created_path.empty() && s.renameIndex < 0 &&
                _wcsicmp(fs::ParentPath(menu_invokes.created_path).c_str(), tab->current_path.c_str()) == 0) {
                tab->pending_template_rename = tab->FlatView() ? fs::NormalizePath(menu_invokes.created_path)
                    : PathFindFileNameW(menu_invokes.created_path.c_str());
                QueueCreatedItemReveal(s, menu_invokes.created_path);
            }
        }
        RefreshActiveTab(s, RefreshReason::ShellNotification);
        ScheduleRecycleRefresh(s);
        RefreshRecycleViews(s, false);
    }
    if (st.completed_ops != s.opsCompleted) {
        const uint64_t finished_count = st.completed_ops - s.opsCompleted;
        s.opsCompleted = st.completed_ops;
        const auto completions = s.ops.DrainCompletions();
        ContinueRenameSequence(s, st, completions);
        const uint64_t refused = st.deletes_without_mutation - s.deletesWithoutMutation;
        s.deletesWithoutMutation = st.deletes_without_mutation;
        const bool refresh_view = !completions.empty() || finished_count > refused;
        for (const auto& outcome : s.ops.DrainDeleteOutcomes()) {
            if (!s.previewDeleteIntent || s.previewDeleteIntent->task_id != outcome.task_id) continue;
            if (outcome.mutated) s.previewDeleteIntent->succeeded = true;
            else if (!outcome.uncertain) s.previewDeleteIntent.reset();
        }
        std::vector<std::wstring> tag_metadata_paths;
        for (const auto& completed : completions) {
            if (completed.volume_label && !completed.sources.empty()) {
                continue;
            }
            // Ask for confirmed index changes on the next tick. Keep any
            // in-flight request and never invent a deletion before capture.
            s.changes.last_query = 0;
            s.changes.last_detail_refresh = 0;
            // Invalidate both sides of every successful mutation. The
            // focused tab refreshes below; background tabs must not
            // reuse a stale snapshot when they are shown later.
            for (const auto& source : completed.sources) {
                const std::wstring parent = fs::ParentPath(source);
                if (!parent.empty()) s.store.MarkDirty(parent);
            }
            for (const auto& destination : completed.destinations) {
                const std::wstring parent = fs::ParentPath(destination);
                if (!parent.empty()) s.store.MarkDirty(parent);
            }
            if (ops::IsCreateOperation(completed.type)) {
                for (const auto& source : completed.sources)
                    QueueCreatedItemReveal(s, source);
            } else if (completed.type == ops::OpType::Copy) {
                for (size_t i = 0; i < completed.sources.size() &&
                                   i < completed.destinations.size(); ++i) {
                    s.places.CloneAssignments(completed.sources[i],
                                               completed.destinations[i]);
                    tag_metadata_paths.push_back(completed.destinations[i]);
                }
            } else if (completed.type == ops::OpType::Move ||
                       completed.type == ops::OpType::Rename ||
                       completed.type == ops::OpType::BatchRename) {
                for (size_t i = 0; i < completed.sources.size() &&
                                   i < completed.destinations.size(); ++i) {
                    if (completed.type == ops::OpType::Rename ||
                        completed.type == ops::OpType::BatchRename) {
                        const auto parent = fs::ParentPath(completed.sources[i]);
                        if (_wcsicmp(parent.c_str(), fs::ParentPath(completed.destinations[i]).c_str()) == 0) {
                            ForEachPane(s, [&](app::Pane& pane) {
                                auto* tab = pane.ActiveTab();
                                if (!tab) return;
                                if (tab->FlatView()) {
                                    const auto source = fs::NormalizePath(completed.sources[i]);
                                    if (!pulse::path::RelativeDescendantPath(tab->current_path, source).empty())
                                        tab->HoldEntryRename(source, fs::NormalizePath(completed.destinations[i]));
                                } else if (_wcsicmp(tab->current_path.c_str(), parent.c_str()) == 0) {
                                    tab->HoldEntryRename(PathFindFileNameW(completed.sources[i].c_str()),
                                                         PathFindFileNameW(completed.destinations[i].c_str()));
                                }
                            });
                        }
                    }
                    s.places.RemapPaths(completed.sources[i],
                                         completed.destinations[i]);
                    tag_metadata_paths.push_back(completed.destinations[i]);
                }
                if (completed.type == ops::OpType::Move &&
                    s.pendingCutClipboardSequence != 0 &&
                    completed.cut_clipboard_sequence == s.pendingCutClipboardSequence) {
                    s.completedCutClipboardPaths.insert(
                        s.completedCutClipboardPaths.end(), completed.sources.begin(),
                        completed.sources.end());
                    auto expected = s.pendingCutClipboardPaths;
                    for (auto& path : expected) path = fs::NormalizePath(std::move(path));
                    if (ops::CutPasteMovedAllPaths(expected, s.completedCutClipboardPaths)) {
                        ops::CompleteCutClipboard(s.pendingCutClipboardSequence,
                                                  s.pendingCutClipboardPaths);
                        s.pendingCutClipboardSequence = 0;
                        s.pendingCutClipboardPaths.clear();
                        s.completedCutClipboardPaths.clear();
                    }
                }
            } else if (completed.type == ops::OpType::RecycleDelete ||
                       completed.type == ops::OpType::RealDelete) {
                for (const auto& source : completed.sources)
                    s.places.RemoveAssignments(source, true);
                s.duplicateScan.RemoveDeleted(completed.sources);
                s.tray.RemoveDeleted(completed.sources);
            }
            if (completed.type == ops::OpType::RecycleDelete ||
                completed.type == ops::OpType::RealDelete ||
                completed.type == ops::OpType::RestoreRecycle ||
                completed.type == ops::OpType::EmptyRecycle) {
                bool recycle_visible = false;
                ForEachPane(s, [&](app::Pane& pane) {
                    if (IsRecycleTab(pane.ActiveTab())) recycle_visible = true;
                });
                const auto n = static_cast<int64_t>(completed.sources.size());
                ScheduleRecycleRefresh(s);
                if (completed.type == ops::OpType::RecycleDelete)
                    BumpRecycleOccupancy(s, n);
                else if (completed.type == ops::OpType::EmptyRecycle)
                    ClearRecycleOccupancy(s);
                else if (completed.type == ops::OpType::RestoreRecycle ||
                         (completed.type == ops::OpType::RealDelete &&
                          recycle_visible))
                    BumpRecycleOccupancy(s, -n);
                RefreshRecycleViews(s, false);
            }
            if (completed.type == ops::OpType::Copy || completed.type == ops::OpType::Move)
                QueueTransferredItemsReveal(s, completed.destinations);
            RefreshStarredViews(s);
            RefreshRecentViews(s);
        }
        if (!tag_metadata_paths.empty())
            QueueTagAds(s, BuildTagAdsUpdates(s.places, tag_metadata_paths, true));
        // An op finished: refresh the view (watcher also fires, this is immediate).
        app::Tab* tab = ActiveTab(s);
        if (tab && refresh_view) {
            s.store.MarkDirty(tab->current_path);
            RefreshActiveTab(s, RefreshReason::OperationCompleted);
        }
        for (const auto& completed : completions) {
            if (completed.volume_label && !completed.sources.empty())
                ApplyDriveLabelRename(s, completed.sources.front(), *completed.volume_label);
        }
        if (s.previewDeleteIntent && s.previewDeleteIntent->succeeded) SyncQuickPreview(s);
    }
    PumpPermissionOperationPrompt(s);
    if (!s.permissionOperationPromptActive) PumpLockedOperationPrompt(s);
    SyncOperationCenters(s);
    RefreshOpenCtxMenu(s);
    InvalidateRect(hwnd, nullptr, FALSE);
}

void RevealPendingCreatedItem(AppState& s, app::Tab& tab) {
    if (tab.pending_created_name.empty() || tab.pending_generation != 0 || !tab.snapshot ||
        tab.snapshot_path != tab.current_path) return;
    const auto found = std::find_if(tab.snapshot->begin(), tab.snapshot->end(), [&](const auto& entry) {
        return tab.ListingKey(entry) == tab.pending_created_name;
    });
    if (found == tab.snapshot->end()) return;
    auto names = tab.pending_created_names;
    if (names.empty()) names.push_back(tab.ListingKey(*found));
    if (names.size() > 1) {
        std::unordered_set<std::wstring> remaining(names.begin(), names.end());
        std::vector<std::wstring> actual_names;
        for (const auto& entry : *tab.snapshot) {
            if (remaining.erase(tab.ListingKey(entry))) actual_names.push_back(tab.ListingKey(entry));
        }
        if (!remaining.empty()) return;
        names = std::move(actual_names);
    } else names.front() = tab.ListingKey(*found);
    const std::wstring name = tab.ListingKey(*found);
    tab.file_groups.Reset();
    tab.RemapSelection(names, name);
    tab.pending_created_name.clear();
    tab.pending_created_names.clear();
    const bool rename = tab.pending_template_rename == name;
    tab.pending_template_rename.clear();
    if (ActiveTab(s) == &tab) {
        ui::PaneViewModel pane;
        app::FillPaneViewModel(pane, *s.pane, &s.places);
        if (pane.ViewIndex(tab.selected_index) < 0) ClearPaneFilter(s);
        EnsureRowVisible(s, tab, tab.selected_index);
        s.scrollTargetY = tab.scroll_y;
        s.scrollAnimating = false;
        if (rename && s.renameIndex < 0 && tab.SelectedCount() == 1 && tab.selected_index >= 0 &&
            tab.ListingKey(tab.EntryAt(tab.selected_index)) == name)
            ShowRenameOverlay(s);
    }
}

void QueueCreatedItemReveal(AppState& s, const std::wstring& path) {
    const std::wstring parent = fs::ParentPath(path);
    const std::wstring name = PathFindFileNameW(path.c_str());
    if (parent.empty() || name.empty()) return;
    ForEachPane(s, [&](app::Pane& pane) {
        auto* tab = pane.ActiveTab();
        if (!tab || _wcsicmp(tab->current_path.c_str(), parent.c_str()) != 0) return;
        tab->pending_created_name = tab->FlatView() ? fs::NormalizePath(path) : name;
        tab->pending_created_names = {tab->pending_created_name};
        RevealPendingCreatedItem(s, *tab);
    });
}

void QueueTransferredItemsReveal(AppState& s, const std::vector<std::wstring>& paths) {
    std::vector<std::wstring> folders;
    ForEachPane(s, [&](app::Pane& pane) {
        auto* tab = pane.ActiveTab();
        if (!tab) return;
        std::vector<std::wstring> names;
        for (const auto& path : paths) {
            const auto parent = fs::ParentPath(path);
            const std::wstring name = tab->FlatView() ? fs::NormalizePath(path) : PathFindFileNameW(path.c_str());
            const bool eligible = tab->FlatView() ? !pulse::path::RelativeDescendantPath(tab->current_path, name).empty()
                : _wcsicmp(tab->current_path.c_str(), parent.c_str()) == 0;
            if (!parent.empty() && !name.empty() && eligible &&
                std::find(names.begin(), names.end(), name) == names.end()) names.push_back(name);
        }
        if (names.empty()) return;
        tab->pending_created_name = names.front();
        tab->pending_created_names = std::move(names);
        // Wait for a snapshot taken after the successful transfer, including replacements.
        if (std::find(folders.begin(), folders.end(), tab->current_path) == folders.end())
            folders.push_back(tab->current_path);
    });
    for (const auto& folder : folders) RefreshPath(s, folder, RefreshReason::OperationCompleted);
}

bool SubmitWithConflictResolution(AppState& s, ops::OpRequest request) {
    // Copy/move conflict discovery is part of the transfer worker's recursive
    // scan. The UI only consumes immutable conflict snapshots.
    return s.ops.Submit(std::move(request)) != 0;
}

// Release one tray batch into the current folder through the ops layer.
void ReleaseTrayBatch(AppState& s, size_t idx) {
    app::Tab* tab = ActiveTab(s);
    if (!tab || idx >= s.tray.batches().size()) return;
    if (fs::IsVirtualPath(tab->current_path) || tab->net_readonly) return;
    const app::TrayBatch& b = s.tray.batches()[idx];
    ops::OpRequest req;
    req.type = b.move_intent ? ops::OpType::Move : ops::OpType::Copy;
    req.dest_dir = tab->current_path;
    std::vector<size_t> submitted;
    for (size_t i = 0; i < b.items.size(); ++i) {
        if (b.items[i].exists) {
            req.sources.push_back(b.items[i].path);
            submitted.push_back(i);
        }
    }
    if (req.sources.empty()) return;
    const auto task = s.ops.Submit(std::move(req));
    if (!task) return;
    for (auto it = submitted.rbegin(); it != submitted.rend(); ++it) s.tray.RemoveItem(idx, *it);
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

// Ctrl+V: release newest tray batch, else paste from the system clipboard.
void PasteIntoCurrent(AppState& s) {
    app::Tab* tab = ActiveTab(s);
    if (!tab || tab->current_path.empty() || tab->net_readonly) return;
    if (app::IsDeviceTab(tab)) {
        if (CanPasteIntoCurrent(s)) app::QueueDeviceOperation(s, L"paste",
            {app::DeviceRegistry::Instance().FolderShellId(tab->current_path)});
        return;
    }
    if (fs::IsVirtualPath(tab->current_path)) return;
    const uint32_t sequence = GetClipboardSequenceNumber();
    const bool file_format = IsClipboardFormatAvailable(CF_HDROP) != 0;
    const bool shell_format = ops::ClipboardHasShellFiles();
    const auto mailbox = s.clipboard_paste_mailbox;
    if (!mailbox || !sequence || (!file_format && !shell_format)) return;

    app::ClipboardPasteResult result;
    result.destination = tab->current_path;
    if (s.appPrefs.staging_tray_enabled && !s.tray.batches().empty())
        result.tray_revision = s.tray.AvailabilityRevision();
    // HDROP can be delay-rendered. Read it on the same STA lane that handles
    // Shell clipboard providers, using the sequence captured by this command.
    const bool queued = s.worker.EnqueueIo([sequence, file_format, shell_format, mailbox,
                                            result = std::move(result)]() mutable {
        if (GetClipboardSequenceNumber() != sequence) return;
        const HRESULT captured = file_format ? ops::ReadClipboardForPaste(sequence, result.clipboard) : S_FALSE;
        if (captured == HRESULT_FROM_WIN32(ERROR_CANCELLED)) return;
        if (captured != S_OK) result.clipboard.sequence = sequence;
        if (FAILED(captured)) {
            mailbox->Publish(std::move(result));
            return;
        }

        result.source = app::ChooseClipboardPasteSource(captured == S_OK, result.clipboard,
            shell_format, captured == S_OK && result.tray_revision.has_value(),
            result.clipboard.sequence, GetClipboardSequenceNumber());
        if (result.source == app::ClipboardPasteSource::None) return;
        if (result.source == app::ClipboardPasteSource::Shell) {
            if (ops::PasteShellClipboard(result.destination, result.clipboard.sequence)) return;
            result.source = app::ClipboardPasteSource::None;
        }
        mailbox->Publish(std::move(result));
    });
    if (!queued) {
        app::ClipboardPasteResult failed;
        failed.clipboard.sequence = sequence;
        mailbox->Publish(std::move(failed));
    }
}

void HandleClipboardPasteResult(AppState& s, WPARAM cookie) {
    if (!s.clipboard_paste_mailbox) return;
    for (auto& result : s.clipboard_paste_mailbox->Take(cookie)) {
        auto& cb = result.clipboard;
        if (cb.sequence != GetClipboardSequenceNumber()) continue;
        if (result.source == app::ClipboardPasteSource::None) {
            s.notification_toast.Show(s.hwnd, l10n::Get(l10n::StringId::OpCopyFailed),
                l10n::Get(l10n::StringId::OperationFailedMessage));
            continue;
        }
        if (result.source == app::ClipboardPasteSource::Tray) {
            const auto* tab = ActiveTab(s);
            if (!tab || tab->current_path != result.destination || tab->net_readonly ||
                !s.appPrefs.staging_tray_enabled || s.tray.batches().empty() ||
                result.tray_revision != s.tray.AvailabilityRevision()) continue;
            const size_t idx = s.tray.batches().size() - 1;
            if (s.tray.batches()[idx].move_intent) s.cutSelection.Clear();
            ReleaseTrayBatch(s, idx);
            continue;
        }
        ops::OpRequest req;
        req.type = cb.cut ? ops::OpType::Move : ops::OpType::Copy;
        req.dest_dir = std::move(result.destination);
        if (cb.cut) req.cut_clipboard_sequence = cb.sequence;
        for (auto& p : cb.paths) req.sources.push_back(fs::NormalizePath(p));
        if (cb.sequence == GetClipboardSequenceNumber() &&
            SubmitWithConflictResolution(s, std::move(req)) && cb.cut) {
            s.cutSelection.Clear();
            if (s.pendingCutClipboardSequence != cb.sequence) {
                s.pendingCutClipboardSequence = cb.sequence;
                s.pendingCutClipboardPaths = std::move(cb.paths);
                s.completedCutClipboardPaths.clear();
            }
        }
    }
}

void DeleteSelected(AppState& s, bool permanent) {
    const auto context = BuildCommandContext(s);
    if (context.shell_selection) return;
    if(DeferContentSelection(s,[=](AppState& v){DeleteSelected(v,permanent);})) return;
    app::Tab* tab = ActiveTab(s);
    if (!tab) return;
    if (context.device_selection) {
        if (!app::IsCommandEnabled(app::CmdDelete, context)) return;
        const auto ids = app::DeviceSelectedIds(*tab);
        ops::DeleteConfirmation confirmation;
        for (const int index : tab->SelectedIndices()) {
            ops::DeleteTarget target;
            target.path = tab->EntryAt(static_cast<size_t>(index)).name;
            target.disposition = ops::DeleteDisposition::Permanent;
            confirmation.plan.targets.push_back(std::move(target));
        }
        const auto spec = ui::BuildDeleteConfirmationSpec(confirmation);
        if (ui::ShowConfirmDialog(s.hwnd, spec, s.darkMode, s.accentColor) &&
            ActiveTab(s) == tab && app::DeviceSelectedIds(*tab) == ids)
            app::QueueDeviceOperation(s, L"delete", ids);
        return;
    }
    if (tab->net_readonly) return;
    if (IsRecycleTab(tab)) {
        ops::OpRequest req;
        req.type = ops::OpType::RealDelete;
        if (tab->snapshot) {
            for (int index : tab->SelectedIndices()) {
                if (index < 0 || index >= static_cast<int>(tab->EntryCount())) continue;
                const fs::DirEntry& entry = tab->EntryAt(static_cast<size_t>(index));
                if (entry.recycle_path.empty()) continue;
                req.sources.push_back(entry.recycle_path);
                req.delete_targets.push_back({entry.full_path.empty() ? entry.recycle_path : entry.full_path,
                    {entry.recycle_path}, true});
            }
        }
        if (req.sources.empty()) return;
        s.ops.Submit(std::move(req));
        return;
    }
    ops::OpRequest req;
    req.type = permanent ? ops::OpType::RealDelete : ops::OpType::RecycleDelete;
    req.sources = SelectedFullPaths(*tab, &req.delete_identities);
    if (req.sources.empty() || std::any_of(req.sources.begin(), req.sources.end(), path::IsDriveRootPath)) return;
    bool conflict = false;
    s.ops.Submit(std::move(req), &conflict);
    if (conflict) {
        s.notification_toast.ShowError(s.hwnd, l10n::Get(l10n::StringId::OpDeleteFailed),
            l10n::Pick(L"该项目已有另一种删除任务。请先在操作中心查看进度。",
                       L"A different delete action is pending for this item. Check the operation center first."));
    }
}

// ---------------------------------------------------------------------------
// Stage 1B-2: built-in Fluent context menu + new-item dropdown.
void RestoreSelected(AppState& s) {
    app::Tab* tab = ActiveTab(s);
    if (!tab || !IsRecycleTab(tab) || !tab->snapshot) return;
    ops::OpRequest req;
    req.type = ops::OpType::RestoreRecycle;
    req.collision_policy = ops::CollisionPolicy::KeepBoth;
    for (int index : tab->SelectedIndices()) {
        if (index < 0 || index >= static_cast<int>(tab->EntryCount())) continue;
        const auto& entry = tab->EntryAt(static_cast<size_t>(index));
        if (entry.full_path.empty() || entry.recycle_path.empty()) continue;
        req.sources.push_back(entry.full_path);
        req.recycle_paths.push_back(entry.recycle_path);
    }
    if (!req.sources.empty()) s.ops.Submit(std::move(req));
}

void EmptyRecycleBin(AppState& s) {
    ops::OpRequest req;
    req.type = ops::OpType::EmptyRecycle;
    req.delete_origin = ops::DeleteOrigin::EmptyRecycle;
    s.ops.Submit(std::move(req));
}
void CollectToTray(AppState& s, bool move_intent) {
    if (BuildCommandContext(s).shell_selection) return;
    if(DeferContentSelection(s,[=](AppState& v){CollectToTray(v,move_intent);})) return;
    app::Tab* tab = ActiveTab(s);
    if (!tab || !tab->snapshot || IsRecycleTab(tab)) return;
    if (app::HasDeviceSelection(*tab)) {
        if (!move_intent || app::IsCommandEnabled(app::CmdCut, BuildCommandContext(s)))
            app::QueueDeviceOperation(s, move_intent ? L"cut" : L"copy", app::DeviceSelectedIds(*tab));
        return;
    }
    std::vector<std::wstring> paths = SelectedFullPaths(*tab);
    if (std::any_of(paths.begin(), paths.end(), path::IsDriveRootPath)) return;
    if (!paths.empty()) {
        if (s.appPrefs.staging_tray_enabled) s.tray.Collect(paths, move_intent);
        // Mirror the cut state onto the list rows (ui.md §5.2 rule 6).
        if (move_intent) s.cutSelection.Set(paths);
        else s.cutSelection.Clear();
        // Interop with Explorer: mirror the collection onto the system clipboard.
        std::vector<std::wstring> cbPaths;
        cbPaths.reserve(paths.size());
        for (const auto& p : paths) cbPaths.push_back(ClipboardPath(p));
        ops::WriteClipboard(cbPaths, move_intent);
        InvalidateRect(s.hwnd, nullptr, FALSE);
    }
}
void EnsureOperationWindow(AppState& s) {
    if (s.operationWindow || s.exit_requested || s.ui_schedule.stopped || !s.hwnd) return;
    const HWND hwnd = s.hwnd;
    s.operationWindow = std::make_unique<ui::FileOperationWindow>();
    ui::FileOperationCallbacks operation_callbacks;
    operation_callbacks.cancel = [hwnd] {
        if (AppState* state = GetAppState(hwnd)) {
            const auto id = state->operationUiTaskId;
            const auto status = state->ops.Status(id);
            if (!status.active || status.task_id != id) return;
            if (status.type == ops::OpType::Copy || status.type == ops::OpType::Move)
                state->ops.CancelTask(id);
            else state->ops.CancelCurrent();
        }
    };
    operation_callbacks.pause = [hwnd] {
        if (AppState* state = GetAppState(hwnd)) state->ops.PauseTask(state->operationUiTaskId);
    };
    operation_callbacks.resume = [hwnd] {
        if (AppState* state = GetAppState(hwnd)) state->ops.ResumeTask(state->operationUiTaskId);
    };
    operation_callbacks.dismiss = [hwnd] {
        if (AppState* state = GetAppState(hwnd)) {
            state->operationDismissedTaskId = state->operationUiTaskId;
            state->operationPinnedByUser = false;
        }
    };
    if (!s.operationWindow->Create(hwnd, std::move(operation_callbacks))) {
        s.operationWindow.reset();
        return;
    }
    s.operationWindow->SetTheme(s.darkMode, s.accentColor);
}
void PinAndShowOperationWindow(AppState& s, uint64_t task_id) {
    EnsureOperationWindow(s);
    if (!s.operationWindow) return;
    const ops::OpStatus status = s.ops.Status(task_id);
    if (task_id && status.task_id != task_id) return;
    if (!status.active && status.summary.empty() && status.last_error.empty()) return;
    s.operationUiTaskId = status.task_id;
    s.operationFinishedAt = {};
    s.operationDismissedTaskId = 0;
    s.operationPinnedByUser = true;
    s.operationAutoShown = true;
    s.operationWindow->Update(status);
    s.operationWindow->Show(true);
}

void ShowBatchRename(AppState& s) {
    if(DeferContentSelection(s,[=](AppState& v){ShowBatchRename(v);})) return;
    app::Tab* tab = ActiveTab(s);
    if (!tab || IsRecycleTab(tab) || tab->net_readonly) return;
    std::vector<std::wstring> paths = SelectedFullPaths(*tab);
    if (paths.size() < 2 || std::any_of(paths.begin(), paths.end(), path::IsDriveRootPath)) return;
    const auto result = ui::ShowBatchRenameDialog(s.hwnd, paths, s.darkMode, s.accentColor);
    if (!result.accepted) return;
    ops::OpRequest req;
    req.type = ops::OpType::BatchRename;
    for (const auto& item : result.items) {
        if (item.status != app::BatchRenameStatus::Ok) continue;
        req.sources.push_back(item.source_path);
        req.new_names.push_back(item.new_name);
    }
    if (req.sources.empty()) return;
    tab->pending_selected_names = req.new_names;
    if (!req.new_names.empty()) tab->pending_selected_name = req.new_names.front();
    s.ops.Submit(std::move(req));
}
static void ReleaseRenameHint(AppState& s, const std::wstring& source_path, const std::wstring& new_name,
                              const ops::NameInput* input) {
    ForEachPane(s, [&](app::Pane& pane) {
        auto* tab = pane.ActiveTab();
        if (!tab || (input && (tab->network_identity != input->origin ||
            tab->navigation_revision != input->navigation))) return;
        if (!tab->FlatView() && !path::EqualInsensitive(tab->current_path, fs::ParentPath(source_path))) return;
        const auto source = tab->FlatView() ? fs::NormalizePath(source_path)
            : std::wstring(PathFindFileNameW(source_path.c_str()));
        const auto target = tab->FlatView() ? source.substr(0, source.find_last_of(L"\\/") + 1) + new_name : new_name;
        // Only the confirmed result may redirect the current selection.
        if (std::erase_if(tab->held_renames, [&](const auto& hint) {
                return hint.old_name == source && hint.new_name == target;
            }) && tab->pending_selected_name == target) CaptureListingSelection(*tab);
    });
}

void UpdateOperationWindow(AppState& s, bool allow_conflict_dialog) {
    s.ui_schedule.operation_window_due = 0;
    UpdateOperationCenter(s);
    if (allow_conflict_dialog) PresentDeleteConfirmation(s);
    const auto pending_status = s.ops.Status();
    if (pending_status.active || !pending_status.summary.empty() || !pending_status.last_error.empty())
        EnsureOperationWindow(s);
    if (!s.operationWindow) return;
    const auto now = std::chrono::steady_clock::now();
    const auto wake_at = [&](std::chrono::steady_clock::time_point deadline) {
        s.ui_schedule.operation_window_due = GetTickCount64() + static_cast<uint64_t>(
            std::chrono::ceil<std::chrono::milliseconds>(deadline - now).count());
    };
    auto name_conflict = s.ops.TakeNameConflict();
    const ops::OpStatus status = s.ops.Status(s.operationPinnedByUser ? s.operationUiTaskId : 0);
    // A fast failure can reach the window before its first active snapshot.
    if ((status.active || status.phase == ops::OpPhase::Failed) && status.task_id != s.operationUiTaskId) {
        s.operationUiTaskId = status.task_id;
        s.operationAutoShown = false;
        s.operationPinnedByUser = false;
        s.operationStartedAt = now;
        s.operationFinishedAt = {};
    }

    s.operationWindow->Update(status);

    if (name_conflict && !s.exit_requested && IsWindowVisible(s.hwnd)) {
        using I = l10n::StringId;
        auto& request = name_conflict->request;
        const auto type = request.type;
        if (type == ops::OpType::Rename)
            ReleaseRenameHint(s, request.sources.front(), request.new_name, request.name_input.get());
        if (name_conflict->task_id == status.task_id) {
            s.operationDismissedTaskId = name_conflict->task_id;
            if (ops::IsCreateOperation(type)) s.pendingRenameName.clear();
        }
        const auto title = type == ops::OpType::PasteAsFile ? I::PasteAsFileFailed
            : type == ops::OpType::CreateFolder ? I::CannotCreateFolder
            : type == ops::OpType::Rename ? I::CannotRename : I::CannotCreateTextFile;
        const bool arbitrary_file = type == ops::OpType::CreateTextFile && !request.name_input->text_document;
        s.notification_toast.ShowError(s.hwnd, arbitrary_file ? l10n::Pick(L"无法新建文件", L"Cannot create file")
            : l10n::Get(title), l10n::Get(I::RenameTargetExists),
            l10n::Pick(L"改名重试…", L"Try another name…"),
            [&s, retry = std::move(request)]() mutable { RetryItemName(s, std::move(retry)); });
    }

    if (s.permissionOperationPromptActive || (!status.active &&
        status.phase == ops::OpPhase::Failed && status.elevation_retry_available &&
        s.ops.IsElevationFailureCurrent(status.task_id))) {
        if (s.operationWindow->IsVisible()) s.operationWindow->Hide();
        return;
    }

    if (allow_conflict_dialog) {
        if (const auto conflict = s.ops.PendingConflict();
            conflict && conflict->token != s.conflictUiToken) {
            s.conflictUiToken = conflict->token;
            if (conflict->rename) {
                ReleaseRenameHint(s, conflict->source, PathFindFileNameW(conflict->destination.c_str()),
                                  conflict->name_input.get());
            }
            const auto decision = ui::PromptFileConflict(s.hwnd, *conflict, s.darkMode, s.accentColor);
            if (const auto* single = std::get_if<ui::ConflictDialogResult>(&decision)) {
                const auto name = single->choice == ops::ConflictChoice::EditName
                    ? EditConflictingName(s, *conflict) : std::wstring{};
                s.ops.ResolveConflict(conflict->token, single->choice, single->apply_to_all, name);
            } else
                s.ops.ResolveConflicts(conflict->token, std::get<std::vector<ops::ConflictResolution>>(decision));
        }
    }

    if (status.task_id != 0 && status.task_id == s.operationDismissedTaskId &&
        !s.operationPinnedByUser) {
        if (s.operationWindow->IsVisible()) s.operationWindow->Hide();
        return;
    }

    if (!IsWindowVisible(s.hwnd)) {
        if (s.operationWindow->IsVisible()) s.operationWindow->Hide();
        return;
    }

    if (status.active) {
        if (status.phase == ops::OpPhase::WaitingForConflict ||
            status.phase == ops::OpPhase::WaitingForDeleteConfirmation) return;
        if (!s.operationAutoShown) {
            const auto show_at = s.operationStartedAt + std::chrono::milliseconds(2000);
            if (status.type == ops::OpType::EmptyRecycle || now >= show_at) {
                s.operationWindow->Show(false);
                s.operationAutoShown = true;
            } else wake_at(show_at);
        }
        return;
    }

    if (status.phase == ops::OpPhase::Cancelled) {
        s.operationWindow->Hide();
        return;
    }
    if (s.operationPinnedByUser) return;

    if (status.phase == ops::OpPhase::Completed) {
        if (s.operationWindow->IsVisible()) {
            if (s.operationFinishedAt.time_since_epoch().count() == 0)
                s.operationFinishedAt = now;
            const auto hide_at = s.operationFinishedAt + std::chrono::milliseconds(600);
            if (now >= hide_at) s.operationWindow->Hide();
            else wake_at(hide_at);
        }
    } else if (status.phase == ops::OpPhase::Failed) {
        // The link form owns the error and recovery paths, including when its tab is hidden.
        if (IsLinkMigrationTask(s, status.task_id)) {
            if (s.operationWindow->IsVisible()) s.operationWindow->Hide();
            return;
        }
        const bool simple = ops::IsCreateOperation(status.type)
                         || status.type == ops::OpType::Rename
                         || status.type == ops::OpType::BatchRename;
        if (simple) {
            if (s.operationWindow->IsVisible()) s.operationWindow->Hide();
            if (status.task_id == 0 || status.task_id == s.operationDismissedTaskId)
                return;
            s.operationDismissedTaskId = status.task_id;
            if (ops::IsCreateOperation(status.type))
                s.pendingRenameName.clear();
            const bool folder = status.type == ops::OpType::CreateFolder;
            const bool file = status.type == ops::OpType::CreateTextFile || status.type == ops::OpType::PasteAsFile;
            const std::wstring title = l10n::Get(folder ? l10n::StringId::CannotCreateFolder
                : status.type == ops::OpType::PasteAsFile ? l10n::StringId::PasteAsFileFailed
                : file ? l10n::StringId::CannotCreateTextFile : l10n::StringId::CannotRename);
            std::wstring message;
            const std::wstring& err = status.last_error;
            const HRESULT failure = status.failure_hr;
            const bool no_access = failure == E_ACCESSDENIED ||
                failure == HRESULT_FROM_WIN32(ERROR_PRIVILEGE_NOT_HELD);
            if (no_access) {
                message = l10n::Get(folder || file
                    ? l10n::StringId::FolderNoWritePermission
                    : l10n::StringId::RenameNoPermission);
            } else if (ops::IsNameCollision(failure)) {
                message = l10n::Get(l10n::StringId::RenameTargetExists);
            } else if (failure == HRESULT_FROM_WIN32(ERROR_INVALID_NAME)) {
                message = l10n::Get(l10n::StringId::InvalidName);
            } else if (!err.empty()) {
                message = err;
            } else {
                message = l10n::Get(l10n::StringId::OperationFailedMessage);
            }
            s.notification_toast.ShowError(s.hwnd, title, std::move(message));
            return;
        }
        if (!s.operationWindow->IsVisible()) s.operationWindow->Show(true);
    }
}

} // namespace pulse

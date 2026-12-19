// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "pane_animations.h"
#include "../ui/edit_host.h"
#include "../ui/file_name_edit_paste.h"
// app_hosted_edit.cpp — extracted from app_main.cpp.
#include "app_internal.h"
#include "command_catalog.h"
#include "shell_selection.h"
#include "../ui/dialog_keyboard.h"
#include "path_aliases_ui.h"
#include "app_ui_schedule.h"
#include "tab_shortcuts.h"
#include "drive_label_rename.h"
#include "../ui/address_search_layout.h"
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
#include "../common/diagnostics_exporter.h"
#include "snapshot_patch.h"
#include "session.h"
#include "context_menu.h"
#include "batch_rename.h"
#include "link_resolve.h"
#include "resource.h"
#include "../ops/clipboard.h"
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
#include <utility>

using namespace pulse;

namespace pulse {
std::wstring FormatAddressPath(const std::wstring& text) {
    // The empty address is This PC, including when submitting its unchanged editor.
    std::wstring t = text;
    if (t.empty()) return {};
    auto start = t.find_first_not_of(L" \"");
    auto end = t.find_last_not_of(L" \"");
    if (start == std::wstring::npos) return {};
    t = t.substr(start, end - start + 1);
    if (t.size() == 2 && t[1] == L':') t += L'\\';
    return t;
}

LRESULT CALLBACK AddressEditProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                        UINT_PTR /*uIdSubclass*/, DWORD_PTR dwRefData);
LRESULT CALLBACK RenameEditProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                       UINT_PTR /*uIdSubclass*/, DWORD_PTR dwRefData);
LRESULT CALLBACK TagRenameEditProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                          UINT_PTR /*uIdSubclass*/, DWORD_PTR dwRefData);
LRESULT CALLBACK FilterEditProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                       UINT_PTR /*uIdSubclass*/, DWORD_PTR dwRefData);
void EnsureEditVisuals(AppState& s);

static void PositionHostedEdit(HWND hwnd, const D2D1_RECT_F& cell, float scale,
                               int left_margin_dip, int right_margin_dip, int minimum_width) {
    POINT pt{ static_cast<int>(std::lround(cell.left)),
              static_cast<int>(std::lround(cell.top)) };
    const int w = std::max(minimum_width, static_cast<int>(std::lround(cell.right - cell.left)));
    const int cellH = std::max(18, static_cast<int>(std::lround(cell.bottom - cell.top)));
    HFONT font = reinterpret_cast<HFONT>(SendMessageW(hwnd, WM_GETFONT, 0, 0));
    int lineH = cellH;
    if (font) {
        HDC hdc = GetDC(hwnd);
        HFONT old = static_cast<HFONT>(SelectObject(hdc, font));
        TEXTMETRICW tm{};
        GetTextMetricsW(hdc, &tm);
        SelectObject(hdc, old);
        ReleaseDC(hwnd, hdc);
        lineH = std::max(1, static_cast<int>(tm.tmHeight));
    }
    lineH = std::min(lineH, cellH);
    const int y = pt.y + std::max(0, (cellH - lineH) / 2);
    const int left = std::max(0, static_cast<int>(std::lround(static_cast<float>(left_margin_dip) * scale)));
    const int right = std::max(0, static_cast<int>(std::lround(static_cast<float>(right_margin_dip) * scale)));
    const LPARAM margins=MAKELPARAM(left,right);
    // Reapplying native margins each parent frame can redraw and scroll the edit.
    if (SendMessageW(hwnd,EM_GETMARGINS,0,0)!=margins)
        SendMessageW(hwnd,EM_SETMARGINS,EC_LEFTMARGIN|EC_RIGHTMARGIN,margins);
    SetWindowPos(hwnd, HWND_TOP, pt.x, y, w, lineH, SWP_NOACTIVATE);
}

void PlaceHostedEdit(HWND hwnd, HWND, const D2D1_RECT_F& cell, float scale,
                     int left_margin_dip, int right_margin_dip) {
    PositionHostedEdit(hwnd, cell, scale, left_margin_dip, right_margin_dip, 40);
}

HWND CreateHostedEdit(AppState& s, SUBCLASSPROC proc) {
    EnsureEditVisuals(s);
    HWND hwnd = ui::CreateChildEdit(s.hwnd);
    if (!hwnd) return nullptr;
    SetWindowTheme(hwnd, L"", L"");
    // Redirected child surfaces remain visible under the parent composition.
    // Native EDIT owns editing and IME; custom painting owns the final bitmap.
    SendMessageW(hwnd, WM_SETFONT, (WPARAM)s.editFont, TRUE);
    SetWindowSubclass(hwnd, proc, 1, reinterpret_cast<DWORD_PTR>(&s));
    return hwnd;
}

void LayoutAddressEditor(AppState& s) {
    if (!s.hwndAddressEdit || !s.hwnd) return;
    // A narrow caption can leave less than 40 px between the search buttons.
    const int minimum_width = s.renderer.VerticalTabs() ? 1 : 40;
    D2D1_RECT_F addr = s.addressSearching ? s.renderer.SearchBarRect((float)s.compositor.Width()) : s.renderer.AddressBarRect((float)s.compositor.Width());
    if (s.addressSearching) {
        auto input = ui::LayoutAddressSearch(addr, s.scale).input;
        const float offset = 6.0f * s.scale * (1.0f - s.addressSearchAnimation);
        input.left += offset;
        input.right += offset;
        PositionHostedEdit(s.hwndAddressEdit, input, s.scale, 0, 0, minimum_width);
        return;
    }
    const float insetX = 10.0f * s.scale;
    const float insetY = 2.0f * s.scale;
    const float offset = 6.0f * s.scale * (1.0f - s.addressPathAnimation);
    PositionHostedEdit(s.hwndAddressEdit,
        D2D1::RectF(addr.left + insetX + offset, addr.top + insetY,
                    addr.right - insetX, addr.bottom - insetY),
        s.scale, 0, 0, minimum_width);
}

void EnsureEditVisuals(AppState& s) {
    if (!s.editFont) s.editFont = ui::typography::CreateEditFont(s.scale);
    if (!s.editBrush) {
        s.editBrush = CreateSolidBrush(s.darkMode ? RGB(30, 30, 30) : RGB(255, 255, 255));
    }
}

void HideRenameOverlay(AppState& s, bool commit);

void ShowAddressEditor(AppState& s, bool searching) {
    app::Tab* tab = ActiveTab(s);
    if (!tab) return;
    if (s.renameIndex >= 0) HideRenameOverlay(s, false);
    if (!s.tagRenameId.empty()) HideTagRenameOverlay(s, true);
    if (s.filterEditing) HideFilterEditor(s, true);
    if (s.addressEditing && s.addressSearching != searching && s.hwndAddressEdit) {
        const int length = GetWindowTextLengthW(s.hwndAddressEdit);
        auto& closing_text = s.addressSearching ? s.addressSearchClosingText : s.addressPathClosingText;
        closing_text.resize(static_cast<size_t>(length) + 1);
        closing_text.resize(GetWindowTextW(s.hwndAddressEdit, closing_text.data(), length + 1));
    }
    s.addressSearching = searching;
    s.addressEditing = true;
    s.addressAnimationTick = app::PaneAnimationTimeMs();
    if (!searching) {
        s.addressPathClosingText.clear();
        if (!s.renderer.MotionEnabled() || s.shot_high_contrast) s.addressPathAnimation = 1.0f;
    }
    // DestroyWindow synchronously sends WM_KILLFOCUS to the old editor.
    s.addressIgnoreKillFocus = true;
    if (s.hwndAddressEdit) {
        if (IsWindow(s.hwndAddressEdit)) DestroyWindow(s.hwndAddressEdit);
        s.hwndAddressEdit = nullptr;
    }
    if (!s.hwndAddressEdit) {
        s.hwndAddressEdit = CreateHostedEdit(s, AddressEditProc);
        if (!s.hwndAddressEdit) {
            s.addressEditing = false;
            s.addressSearching = false;
            s.addressIgnoreKillFocus = false;
            return;
        }
    }
    const std::wstring shown = ClipboardPath(tab->current_path);
    const auto cue = shown.empty() ? l10n::Get(l10n::StringId::ThisPc) : std::wstring{};
    SendMessageW(s.hwndAddressEdit, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(cue.c_str()));
    SetWindowTextW(s.hwndAddressEdit, shown.c_str());
    LayoutAddressEditor(s);
    s.compositor.SetEditOpacity(s.hwndAddressEdit, ui::AddressSearchContentOpacity(
        searching ? s.addressSearchAnimation : s.addressPathAnimation));
    ShowWindow(s.hwndAddressEdit, SW_SHOW);
    SetForegroundWindow(GetAncestor(s.hwndAddressEdit, GA_ROOT));
    SetFocus(s.hwndAddressEdit);
    SendMessageW(s.hwndAddressEdit, EM_SETSEL, 0, -1);
    s.addressIgnoreKillFocus = false;
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

void HideAddressEditor(AppState& s, bool navigate) {
    if (!s.hwndAddressEdit) return;
    if (s.searchHistoryOpen && s.menu) s.menu->RequestDismiss();
    FlushAddressSearch(s);
    SaveAddressSearchDraft(s);
    if (s.addressSearching) {
        const int length = GetWindowTextLengthW(s.hwndAddressEdit);
        s.addressSearchClosingText.resize(static_cast<size_t>(length) + 1);
        s.addressSearchClosingText.resize(GetWindowTextW(s.hwndAddressEdit,
            s.addressSearchClosingText.data(), length + 1));
    } else if (s.addressEditing) {
        const int length = GetWindowTextLengthW(s.hwndAddressEdit);
        s.addressPathClosingText.resize(static_cast<size_t>(length) + 1);
        s.addressPathClosingText.resize(GetWindowTextW(s.hwndAddressEdit,
            s.addressPathClosingText.data(), length + 1));
    }
    if (navigate) {
        wchar_t buf[MAX_PATH * 4];
        GetWindowTextW(s.hwndAddressEdit, buf, ARRAYSIZE(buf));
        std::wstring resolved;
        if (!ResolvePathAlias(s, buf, resolved)) resolved = FormatAddressPath(buf);
        if (!resolved.empty()) NavigateTo(s, resolved);
    }
    s.addressIgnoreKillFocus = true;
    ShowWindow(s.hwndAddressEdit, SW_HIDE);
    s.addressEditing = false;
    s.addressSearching = false;
    s.addressAnimationTick = app::PaneAnimationTimeMs();
    if (s.hwnd) SetFocus(s.hwnd);
    s.addressIgnoreKillFocus = false;
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

void ApplyFilterCue(AppState& s) {
    if (!s.hwndFilterEdit) return;
    s.filterCue = l10n::Get(s.filterSelectMode
        ? l10n::StringId::SelectWildcardHint
        : l10n::StringId::ItemFilterSyntax);
    SendMessageW(s.hwndFilterEdit, EM_SETCUEBANNER, TRUE,
                 reinterpret_cast<LPARAM>(s.filterCue.c_str()));
}

void LayoutFilterEditor(AppState& s) {
    if (!s.hwndFilterEdit || !s.hwnd || !s.filterEditing) return;
    const float expand = s.pane ? s.pane->filter_expand : 0.0f;
    const auto* tab = ActiveTab(s);
    const auto bounds = D2D1::RectF(0, 0, static_cast<float>(s.compositor.Width()),
                                    static_cast<float>(s.compositor.Height()));
    const auto input = s.renderer.FilterEditRect(bounds, expand, tab && !tab->filter_text.empty(), IsRecycleTab(tab));
    PositionHostedEdit(s.hwndFilterEdit, input, s.scale, 0, 0, 1);
}

void ShowFilterEditor(AppState& s, bool select_mode) {
    app::Tab* tab = ActiveTab(s);
    if (!tab) return;
    if (select_mode) {
        s.filterSelectMode = true;
        s.filterSelectRestore = tab->filter_text;
    } else if (!s.filterEditing) {
        s.filterSelectMode = false;
        s.filterSelectRestore.clear();
    }
    if (s.filterEditing && s.hwndFilterEdit && !s.filterFocusPending) {
        ApplyFilterCue(s);
        SetForegroundWindow(GetAncestor(s.hwndFilterEdit, GA_ROOT));
        SetFocus(s.hwndFilterEdit);
        SendMessageW(s.hwndFilterEdit, EM_SETSEL, 0, -1);
        return;
    }
    if (s.renameIndex >= 0) HideRenameOverlay(s, false);
    if (!s.tagRenameId.empty()) HideTagRenameOverlay(s, true);
    if (s.addressEditing) HideAddressEditor(s, false);
    s.filterEditing = true;
    if (!s.hwndFilterEdit) {
        s.hwndFilterEdit = CreateHostedEdit(s, FilterEditProc);
        if (!s.hwndFilterEdit) {
            s.filterEditing = false;
            s.filterSelectMode = false;
            return;
        }
    }
    s.filterIgnoreKillFocus = true;
    SetWindowTextW(s.hwndFilterEdit, tab->filter_text.c_str());
    ApplyFilterCue(s);
    ShowWindow(s.hwndFilterEdit, SW_HIDE);
    s.filterFocusPending = true;
    s.filterIgnoreKillFocus = false;
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

void ShowWildcardSelect(AppState& s) {
    ShowFilterEditor(s, true);
}

void SyncFilterEditor(AppState& s) {
    if (!s.filterEditing || s.filterIgnoreKillFocus || !s.hwndFilterEdit) return;
    if (auto* tab = ActiveTab(s)) {
        s.filterTab = tab;
        s.filterGeneration = tab->view_generation;
        s.filterContext = tab->current_path;
        s.filterDue = GetTickCount64() + 250;
        if (!s.filterFocusPending) LayoutFilterEditor(s);
    }
}

bool TickFilterEditor(AppState& s, uint64_t now) {
    if (!s.filterDue || now < s.filterDue || s.filterComposing) return false;
    s.filterDue = 0;
    auto* tab = ActiveTab(s);
    if (!s.filterEditing || !s.hwndFilterEdit || !tab || tab != s.filterTab ||
        tab->view_generation != s.filterGeneration || tab->current_path != s.filterContext) return false;
    wchar_t text[512]{};
    GetWindowTextW(s.hwndFilterEdit, text, ARRAYSIZE(text));
    if (tab->filter_text == text) return false;
    CancelScrollAnimation(s);
    tab->filter_text = text;
    tab->scroll_y = tab->scroll_x = 0;
    s.scrollTargetY = 0;
    if (tab->content_results) RefreshContentResults(s);
    return true;
}

void ClearPaneFilter(AppState& s) {
    if (s.filterEditing) HideFilterEditor(s, false);
    CancelScrollAnimation(s);
    if (auto* tab = ActiveTab(s)) {
        tab->filter_text.clear();
        tab->scroll_y = 0;
        tab->scroll_x = 0;
        s.scrollTargetY = 0;
    }
    if (s.hwnd) { SetFocus(s.hwnd); InvalidateRect(s.hwnd, nullptr, FALSE); }
}

void HideFilterEditor(AppState& s, bool commit) {
    if (!s.hwndFilterEdit || !s.filterEditing) return;
    if (commit && !s.filterComposing) TickFilterEditor(s, UINT64_MAX);
    s.filterDue = 0;
    s.filterTab = nullptr;
    s.filterContext.clear();
    s.filterComposing = false;
    const bool owned_focus = GetFocus() == s.hwndFilterEdit;
    const bool select_mode = s.filterSelectMode;
    const std::wstring restore = s.filterSelectRestore;
    wchar_t buf[512]{};
    GetWindowTextW(s.hwndFilterEdit, buf, ARRAYSIZE(buf));
    s.filterIgnoreKillFocus = true;
    ShowWindow(s.hwndFilterEdit, SW_HIDE);
    s.filterEditing = false;
    s.filterFocusPending = false;
    s.filterSelectMode = false;
    s.filterSelectRestore.clear();
    if (s.hwnd && owned_focus) SetFocus(s.hwnd);
    s.filterIgnoreKillFocus = false;
    if (app::Tab* tab = ActiveTab(s)) {
        if (select_mode) {
            if(commit && tab->content_results) {
                SelectContentPattern(s,buf);
                InvalidateRect(s.hwnd,nullptr,FALSE); return;
            }
            if (commit) {
                tab->filter_text = buf;
                std::vector<int> matches;
                app::CollectFilterMatches(*tab, &s.places, matches);
                tab->SelectIndices(matches);
                tab->filter_text.clear();
                if (tab->selected_index >= 0) EnsureRowVisible(s, *tab, tab->selected_index);
            } else {
                tab->filter_text = restore;
            }
        } else if (commit) {
            tab->filter_text = buf;
        }
    }
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

// Incremental directory notifications remap selection independently of a full listing refresh.
static void RemapRenameIndex(AppState& s) {
    const auto* tab = ActiveTab(s);
    if (tab && tab->selected_index >= 0 && tab->selected_index != s.renameIndex &&
        !s.renameEditPath.empty() && EntryFullPath(*tab, tab->selected_index) == s.renameEditPath)
        s.renameIndex = tab->selected_index;
}

void LayoutRenameOverlay(AppState& s) {
    if (!s.hwndRenameEdit || s.renameIndex < 0 || !s.hwnd) return;
    RemapRenameIndex(s);
    ui::WindowViewModel vm = BuildVm(s, false);
    D2D1_RECT_F field{};
    for (const auto& slot : vm.pane_slots) {
        if (!slot.focused) continue;
        const auto list = s.renderer.PaneListRect(slot.pane, slot.rect);
        field = s.renderer.RenameFieldRect(slot.pane, list, s.renameIndex);
        break;
    }
    if (field.right <= field.left) return;
    // Seat the EDIT inside the Fluent frame: frame stroke + text padding.
    const float insetX = 3.0f * s.scale;
    const float insetY = 2.0f * s.scale;
    field.left += insetX;
    field.right -= insetX;
    field.top += insetY;
    field.bottom -= insetY;
    PlaceHostedEdit(s.hwndRenameEdit, s.hwnd, field, s.scale, 4, 4);
}
void ShowRenameOverlay(AppState& s, bool advance) {
    const auto context = BuildCommandContext(s);
    if (context.shell_selection || (context.device_selection && !app::IsCommandEnabled(app::CmdRename, context))) return;
    if (DeferContentSelection(s, [advance](AppState& v) { ShowRenameOverlay(v, advance); })) return;
    app::Tab* tab = ActiveTab(s);
    if (!tab || !tab->snapshot || tab->selected_index < 0) return;
    if (tab->selected_index < static_cast<int>(tab->EntryCount()) &&
        tab->EntryAt(static_cast<size_t>(tab->selected_index)).change_record_only) return;
    if ((!context.device_selection && tab->net_readonly) || IsRecycleTab(tab)) return;
    if (tab->SelectedCount() >= 2) {
        ShowBatchRename(s);
        return;
    }
    if (tab->selected_index >= (int)tab->EntryCount()) return;
    if (!s.tagRenameId.empty()) HideTagRenameOverlay(s, true);
    if (s.addressEditing) HideAddressEditor(s, false);
    if (s.filterEditing) HideFilterEditor(s, true);
    s.renameStep = {};
    s.renameIndex = tab->selected_index;
    EnsureRowVisible(s, *tab, s.renameIndex, advance);

    // Protect the new model index before tearing down a focused old editor.
    s.renameIgnoreKillFocus = true;
    if (s.hwndRenameEdit) {
        if (IsWindow(s.hwndRenameEdit)) DestroyWindow(s.hwndRenameEdit);
        s.hwndRenameEdit = nullptr;
    }
    if (!s.hwndRenameEdit) {
        s.hwndRenameEdit = CreateHostedEdit(s, RenameEditProc);
        if (!s.hwndRenameEdit) {
            s.renameIndex = -1;
            s.renameIgnoreKillFocus = false;
            return;
        }
    }

    const auto entry = tab->EntryAt(s.renameIndex);
    const auto full = EntryFullPath(*tab, s.renameIndex);
    s.renameEditPath = full;
    const std::wstring name = path::IsDriveRootPath(full)
        ? app::DriveLabelFromDisplayName(full, entry.name) : entry.name;
    SetWindowTextW(s.hwndRenameEdit, name.c_str());
    LayoutRenameOverlay(s);
    ShowWindow(s.hwndRenameEdit, SW_SHOW);
    if (!advance) SetForegroundWindow(GetAncestor(s.hwndRenameEdit, GA_ROOT));
    SetFocus(s.hwndRenameEdit);
    int stem = (int)name.find_last_of(L'.');
    bool isDir = tab->EntryAt(s.renameIndex).is_dir;
    SendMessageW(s.hwndRenameEdit, EM_SETSEL, 0, (stem > 0 && !isDir) ? stem : -1);
    s.renameIgnoreKillFocus = false;
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

static AppState::RenameStep AdjacentRenameItem(AppState& s, const app::Tab& tab, int index, int direction) {
    const auto& pane = BuildVm(s, false).pane;
    const int count = static_cast<int>(pane.EntryCount());
    int row = pane.ViewIndex(index);
    if (row < 0 || row >= count) return {};
    for (int scanned = 1; scanned < count; ++scanned) {
        row += direction;
        if (row < 0) row = count - 1;
        if (row >= count) row = 0;
        const int source = pane.SourceIndex(row);
        if (!tab.EntryVisible(source)) continue;
        const auto entry = tab.EntryAt(source);
        // An unloaded content-search page has no reliable identity yet.
        if (tab.content_results && entry.change_record_only) break;
        if (fs::IsDevicePath(entry.full_path) && (!app::IsDeviceTab(&tab) ||
            !(entry.device_actions & fs::DeviceRename) || entry.shell_id.empty())) continue;
        auto path = EntryFullPath(tab, source);
        if (!path.empty()) return {0, tab.network_identity, tab.navigation_revision, source, std::move(path), {}};
    }
    return {};
}

static void OpenRenameStep(AppState& s, const AppState::RenameStep& step) {
    auto* tab = ActiveTab(s);
    if (!tab || step.index < 0 || tab->network_identity != step.tab ||
        tab->navigation_revision != step.navigation || s.exit_requested ||
        s.renameIndex >= 0 || GetFocus() != s.hwnd) return;
    int index = step.index;
    if (EntryFullPath(*tab, index) != step.path) {
        if (tab->content_results) return;
        index = app::FindShellSelectionRow(*tab, step.path);
        if (index < 0 || EntryFullPath(*tab, index) != step.path) return;
    }
    if (!tab->EntryVisible(index) || BuildVm(s, false).pane.ViewIndex(index) < 0) return;
    tab->SelectOnly(index);
    ShowRenameOverlay(s, true);
}

void ContinueRenameSequence(AppState& s, const ops::OpStatus& status,
                            const std::vector<ops::CompletedOperation>& completions) {
    if (!s.renameStep.task) return;
    const auto completed = std::find_if(completions.begin(), completions.end(), [&](const auto& op) {
        return op.type == ops::OpType::Rename && op.task_id == s.renameStep.task;
    });
    if (completed == completions.end()) {
        if (!status.active && status.task_id == s.renameStep.task) s.renameStep = {};
        return;
    }
    const auto step = std::exchange(s.renameStep, {});
    const auto* tab = ActiveTab(s);
    if (!tab || tab->SelectedCount() != 1 || completed->sources.empty()) return;
    // The directory watcher may have already moved the source in the sorted list.
    const auto selected = EntryFullPath(*tab, tab->selected_index);
    if (!app::SameShellPath(selected, completed->sources.front()) &&
        (completed->destinations.empty() || !app::SameShellPath(selected, completed->destinations.front()))) return;
    OpenRenameStep(s, step);
}

bool ContinueDeviceRenameSequence(AppState& s, const app::DeviceOperationResult& result) {
    if (!s.renameStep.device_request || !result.request_id ||
        result.request_id != s.renameStep.device_request->load()) return false;
    const auto step = std::exchange(s.renameStep, {});
    const auto* tab = ActiveTab(s);
    if (result.cancelled || FAILED(result.error) || result.names.empty() ||
        !app::IsDeviceTab(tab) || result.folder != tab->current_path || tab->SelectedCount() != 1 ||
        EntryFullPath(*tab, tab->selected_index) != s.renameEditPath) return false;
    OpenRenameStep(s, step);
    return s.renameIndex >= 0;
}

static void FinishRenameOverlay(AppState& s, bool commit, int direction) {
    if (!s.hwndRenameEdit) return;
    if (s.renameIndex < 0) {
        if (IsWindow(s.hwndRenameEdit) && IsWindowVisible(s.hwndRenameEdit))
            ShowWindow(s.hwndRenameEdit, SW_HIDE);
        return;
    }
    if (commit) RemapRenameIndex(s);
    const int index = s.renameIndex;
    AppState::RenameStep unchanged;
    s.renameIndex = -1;
    if (commit) {
        app::Tab* tab = ActiveTab(s);
        wchar_t buf[512];
        GetWindowTextW(s.hwndRenameEdit, buf, ARRAYSIZE(buf));
        // A notification may have replaced the edited row before the key arrived.
        const auto full = tab ? EntryFullPath(*tab, index) : std::wstring{};
        if (tab && !full.empty() && full == s.renameEditPath) {
            const bool drive = path::IsDriveRootPath(full);
            const auto entry = tab->EntryAt(index);
            const auto old_name = drive ? app::DriveLabelFromDisplayName(full, entry.name) : entry.name;
            if (buf == old_name) {
                if (direction) unchanged = AdjacentRenameItem(s, *tab, index, direction);
            } else if (fs::IsDevicePath(entry.full_path)) {
                if (app::IsDeviceTab(tab) && (entry.device_actions & fs::DeviceRename) && buf[0]) {
                    if (direction) s.renameStep = AdjacentRenameItem(s, *tab, index, direction);
                    if (s.renameStep.index >= 0)
                        s.renameStep.device_request = std::make_shared<std::atomic<uint32_t>>(0);
                    app::QueueDeviceOperation(s, L"rename", {entry.shell_id}, buf, s.renameStep.device_request);
                }
            } else if (drive || buf[0]) {
                if (direction) s.renameStep = AdjacentRenameItem(s, *tab, index, direction);
                ops::OpRequest req;
                req.type = ops::OpType::Rename;
                req.sources.push_back(full);
                req.new_name = buf;
                if (!drive) req.name_input = std::make_shared<ops::NameInput>(ops::NameInput{
                    tab->network_identity, tab->navigation_revision, tab->current_path, buf, false, entry.is_dir});
                std::wstring new_key = drive ? app::DriveDisplayName(full, buf) : buf;
                if (tab->FlatView()) {
                    if (new_key.find_first_of(L"\\/") == std::wstring::npos) {
                        new_key = full.substr(0, full.size() - entry.name.size()) + new_key;
                        tab->HoldEntryRename(full, new_key);
                    } else {
                        new_key = full;
                    }
                } else if (!drive) {
                    tab->HoldEntryRename(entry.name, new_key);
                }
                tab->pending_selected_name = std::move(new_key);
                tab->pending_selected_names = { tab->pending_selected_name };
                const auto task = s.ops.Submit(std::move(req));
                if (s.renameStep.index >= 0) s.renameStep.task = task;
            }
        }
    }
    s.renameIgnoreKillFocus = true;
    ShowWindow(s.hwndRenameEdit, SW_HIDE);
    if (s.hwnd) SetFocus(s.hwnd);
    s.renameIgnoreKillFocus = false;
    InvalidateRect(s.hwnd, nullptr, FALSE);
    if (unchanged.index >= 0) OpenRenameStep(s, unchanged);
}

void HideRenameOverlay(AppState& s, bool commit) {
    FinishRenameOverlay(s, commit, 0);
}

bool TagRenameCell(AppState& s, const app::TagId& tag_id, D2D1_RECT_F& cell) {
    ui::WindowViewModel vm = BuildVm(s);
    const std::wstring path = app::MakeTagPath(tag_id);
    for (int group = 0; group < static_cast<int>(vm.sidebar.size()); ++group) {
        for (int item = 0; item < static_cast<int>(vm.sidebar[group].items.size()); ++item) {
            if (vm.sidebar[group].items[item].path != path) continue;
            if (!s.renderer.TagItemRect(vm, static_cast<float>(s.compositor.Width()),
                                        static_cast<float>(s.compositor.Height()),
                                        group, item, &cell)) {
                return false;
            }
            cell.left += 34.0f * s.scale;
            cell.right -= 38.0f * s.scale;
            cell.top += 2.0f * s.scale;
            cell.bottom -= 2.0f * s.scale;
            return cell.right > cell.left;
        }
    }
    return false;
}

void LayoutTagRenameOverlay(AppState& s) {
    if (!s.hwndTagRenameEdit || s.tagRenameId.empty() || !s.hwnd) return;
    D2D1_RECT_F cell{};
    if (TagRenameCell(s, s.tagRenameId, cell))
        PlaceHostedEdit(s.hwndTagRenameEdit, s.hwnd, cell, s.scale, 0, 0);
}

void ShowTagRenameOverlay(AppState& s, const app::TagId& tag_id) {
    if (!s.places.CanEditTags()) { MessageBeep(MB_ICONWARNING); return; }
    const app::ColorTag* tag = s.places.FindTag(tag_id);
    if (!tag) return;
    if (s.renameIndex >= 0) HideRenameOverlay(s, false);
    if (s.addressEditing) HideAddressEditor(s, false);
    if (s.filterEditing) HideFilterEditor(s, true);
    s.tagRenameId = tag_id;
    if (!s.hwndTagRenameEdit)
        s.hwndTagRenameEdit = CreateHostedEdit(s, TagRenameEditProc);
    if (!s.hwndTagRenameEdit) {
        s.tagRenameId.clear();
        return;
    }
    s.tagRenameIgnoreKillFocus = true;
    SetWindowTextW(s.hwndTagRenameEdit, tag->name.c_str());
    LayoutTagRenameOverlay(s);
    ShowWindow(s.hwndTagRenameEdit, SW_SHOW);
    SetForegroundWindow(GetAncestor(s.hwndTagRenameEdit, GA_ROOT));
    SetFocus(s.hwndTagRenameEdit);
    SendMessageW(s.hwndTagRenameEdit, EM_SETSEL, 0, -1);
    s.tagRenameIgnoreKillFocus = false;
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

void HideTagRenameOverlay(AppState& s, bool commit) {
    if (!s.hwndTagRenameEdit || s.tagRenameId.empty()) return;
    const app::TagId tag_id = s.tagRenameId;
    if (commit) {
        wchar_t text[512]{};
        GetWindowTextW(s.hwndTagRenameEdit, text, ARRAYSIZE(text));
        const app::ColorTag* before = s.places.FindTag(tag_id);
        if (before && before->name != text) {
            const std::vector<std::wstring> affected = s.places.PathsForTag(tag_id);
            if (s.places.RenameTag(tag_id, text))
                QueueTagAds(s, BuildTagAdsUpdates(s.places, affected));
            else
                MessageBeep(MB_ICONWARNING);
        }
    }
    s.tagRenameId.clear();
    s.tagRenameIgnoreKillFocus = true;
    ShowWindow(s.hwndTagRenameEdit, SW_HIDE);
    if (s.hwnd) SetFocus(s.hwnd);
    s.tagRenameIgnoreKillFocus = false;
    InvalidateRect(s.hwnd, nullptr, FALSE);
}


D2D1_COLOR_F HostedEditForeground(const AppState& s) {
    return ui::ChildEditColor(ui::ChildEditTextColor(s.darkMode));
}

D2D1_COLOR_F HostedEditBackground(const AppState& s) {
    return ui::ChildEditColor(ui::ChildEditBackColor(s.darkMode));
}

IDWriteTextFormat* HostedEditFormat(AppState& s, HWND hwnd) {
    if (hwnd == s.hwndAddressEdit) return s.compositor.AddressFormat();
    return s.compositor.TextFormat();
}

bool HandleHostedEditMessage(AppState& s, HWND hwnd, UINT msg, WPARAM wParam,
                                    LPARAM lParam, LRESULT& result) {
    if (HandleHostedEditShortcut(s, msg, wParam, lParam)) {
        result = 0;
        return true;
    }
    EnsureEditVisuals(s);
    return ui::HandleChildEditMessage(s.compositor, HostedEditFormat(s, hwnd),
        HostedEditForeground(s), HostedEditBackground(s), ui::ChildEditBackBrush(s.editBrush),
        hwnd, msg, wParam, lParam, result);
}

static LRESULT DefPresentedHostedEditProc(AppState* s, HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (!s) return DefSubclassProc(hwnd, msg, wParam, lParam);
    return ui::DefPresentedChildEditProc(s->compositor, HostedEditFormat(*s, hwnd),
        HostedEditForeground(*s), HostedEditBackground(*s), hwnd, msg, wParam, lParam);
}
bool HandleHostedEditShortcut(AppState& s, UINT msg, WPARAM wParam, LPARAM lParam) {
    if ((msg == WM_KEYDOWN || msg == WM_CHAR) &&
        app::IsTabShortcut(static_cast<UINT>(wParam),
                           (GetKeyState(VK_CONTROL) & 0x8000) != 0,
                           (GetKeyState(VK_SHIFT) & 0x8000) != 0,
                           (GetKeyState(VK_MENU) & 0x8000) != 0)) {
        if (msg == WM_KEYDOWN) HandleKeyDown(&s, s.hwnd, msg, wParam, lParam);
        return true;
    }
    return false;
}
LRESULT CALLBACK AddressEditProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                        UINT_PTR /*uIdSubclass*/, DWORD_PTR dwRefData) {
    AppState* s = reinterpret_cast<AppState*>(dwRefData);
    if (s && msg == WM_IME_STARTCOMPOSITION) s->addressSearchComposing = true;
    if (s && msg == WM_IME_ENDCOMPOSITION) {
        s->addressSearchComposing = false;
        QueueAddressSearch(*s);
    }

    if (s && s->addressSearchComposing && (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN || msg == WM_CHAR))
        return DefPresentedHostedEditProc(s, hwnd, msg, wParam, lParam);
    if (s && msg == WM_LBUTTONDOWN && s->addressSearching) {
        s->searchHistoryPointerClosing = s->searchHistoryOpen;
        if (s->searchHistoryPointerClosing && s->menu) s->menu->RequestDismiss();
    }
    if (s && msg == WM_LBUTTONUP && s->addressSearching) {
        const bool closing = s->searchHistoryPointerClosing;
        s->searchHistoryPointerClosing = false;
        if (!closing && !s->searchHistoryOpen)
            PostMessageW(s->hwnd, WM_SEARCH_HISTORY, 0, 0);
    }
    LRESULT handled = 0;
    if (s && HandleHostedEditMessage(*s, hwnd, msg, wParam, lParam, handled)) return handled;
    switch (msg) {
    case WM_KEYDOWN:
        if (s->addressSearching && wParam == VK_DOWN) {
            ShowAddressSearchHistory(*s);
            return 0;
        }
        if ((GetKeyState(VK_CONTROL) & 0x8000) &&
            (wParam == L'K' || wParam == L'L')) {
            if (wParam == L'K' && !(GetKeyState(VK_SHIFT) & 0x8000)) {
                ShowAddressSearch(*s);
                return 0;
            }
            HideAddressEditor(*s, false);
            ShowOmnibar(*s, wParam == L'K' ? OmnibarMode::Mixed : OmnibarMode::Path);
            return 0;
        }
        if (s->addressSearching && wParam == VK_TAB) {
            ShowAddressSearchScope(*s);
            return 0;
        }
        if (wParam == VK_RETURN) {
            if (s->addressSearching) SubmitAddressSearch(*s);
            else HideAddressEditor(*s, true);
            return 0;
        }
        if (wParam == VK_ESCAPE) {
            if (s->menu && s->menu->IsOpen()) s->menu->RequestDismiss();
            else if (s->addressSearching) ExitAddressSearch(*s);
            else HideAddressEditor(*s, false);
            return 0;
        }
        break;
    case WM_CHAR:
        // The queued character still arrives after WM_KEYDOWN closes the editor.
        if (wParam == VK_RETURN || wParam == VK_ESCAPE ||
            (s->addressSearching && wParam == VK_TAB))
            return 0;
        break;
    case WM_KILLFOCUS:
        if (s->addressSearching && reinterpret_cast<HWND>(wParam) == s->hwnd) break;
        if (!s->addressIgnoreKillFocus) HideAddressEditor(*s, false);
        break;
    }
    return DefPresentedHostedEditProc(s, hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK FilterEditProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                       UINT_PTR /*uIdSubclass*/, DWORD_PTR dwRefData) {
    AppState* s = reinterpret_cast<AppState*>(dwRefData);
    if (s && msg == WM_IME_STARTCOMPOSITION) s->filterComposing = true;
    if (s && msg == WM_IME_ENDCOMPOSITION) {
        const LRESULT result = DefPresentedHostedEditProc(s, hwnd, msg, wParam, lParam);
        s->filterComposing = false;
        SyncFilterEditor(*s);
        SyncUiScheduling(*s);
        return result;
    }
    if (s && s->filterComposing && (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN || msg == WM_CHAR))
        return DefPresentedHostedEditProc(s, hwnd, msg, wParam, lParam);
    LRESULT handled = 0;
    if (s && HandleHostedEditMessage(*s, hwnd, msg, wParam, lParam, handled)) return handled;
    switch (msg) {
    case WM_KEYDOWN:
        if (wParam == VK_RETURN || wParam == VK_ESCAPE) {
            HideFilterEditor(*s, wParam == VK_RETURN);
            return 0;
        }
        break;
    case WM_CHAR:
        if (wParam == VK_RETURN || wParam == VK_ESCAPE) return 0;
        {
            LRESULT lr = DefPresentedHostedEditProc(s, hwnd, msg, wParam, lParam);
            SyncFilterEditor(*s);
            return lr;
        }
    case WM_KILLFOCUS:
        if (!s->filterIgnoreKillFocus) HideFilterEditor(*s, true);
        break;
    }
    return DefPresentedHostedEditProc(s, hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK RenameEditProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                       UINT_PTR /*uIdSubclass*/, DWORD_PTR dwRefData) {
    AppState* s = reinterpret_cast<AppState*>(dwRefData);
    ui::TrackDialogEditComposition(hwnd, msg);
    if (ui::DialogEditComposing(hwnd) &&
        (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN || msg == WM_CHAR || msg == WM_SYSCHAR))
        return DefPresentedHostedEditProc(s, hwnd, msg, wParam, lParam);
    if (s && (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN)) {
        const auto command = app::LookupRenameShortcut(static_cast<unsigned>(wParam),
            (GetKeyState(VK_CONTROL) & 0x8000) != 0, (GetKeyState(VK_SHIFT) & 0x8000) != 0,
            (GetKeyState(VK_MENU) & 0x8000) != 0);
        if (command == app::CmdRenameNext || command == app::CmdRenamePrevious) {
            FinishRenameOverlay(*s, true, command == app::CmdRenameNext ? 1 : -1);
            return 0;
        }
    }
    // TranslateMessage can still target the old EDIT after an asynchronous submission.
    if (s && s->renameIndex < 0 && (msg == WM_CHAR || msg == WM_SYSCHAR)) return 0;
    if (ui::HandleFileNamePaste(hwnd, msg, wParam)) return 0;
    LRESULT handled = 0;
    if (s && HandleHostedEditMessage(*s, hwnd, msg, wParam, lParam, handled)) return handled;
    switch (msg) {
    case WM_KEYDOWN:
        if (wParam == VK_RETURN) {
            HideRenameOverlay(*s, true);
            return 0;
        }
        if (wParam == VK_ESCAPE) {
            HideRenameOverlay(*s, false);
            return 0;
        }
        break;
    case WM_CHAR:
        // TranslateMessage queues this before WM_KEYDOWN hides the editor.
        if (wParam == VK_RETURN || wParam == VK_ESCAPE) return 0;
        break;
    case WM_KILLFOCUS:
        if (!s->renameIgnoreKillFocus) HideRenameOverlay(*s, true);
        break;
    }
    return DefPresentedHostedEditProc(s, hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK TagRenameEditProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                          UINT_PTR /*uIdSubclass*/, DWORD_PTR dwRefData) {
    AppState* s = reinterpret_cast<AppState*>(dwRefData);
    LRESULT handled = 0;
    if (s && HandleHostedEditMessage(*s, hwnd, msg, wParam, lParam, handled)) return handled;
    switch (msg) {
    case WM_KEYDOWN:
        if (wParam == VK_RETURN) {
            HideTagRenameOverlay(*s, true);
            return 0;
        }
        if (wParam == VK_ESCAPE) {
            HideTagRenameOverlay(*s, false);
            return 0;
        }
        break;
    case WM_KILLFOCUS:
        if (!s->tagRenameIgnoreKillFocus) HideTagRenameOverlay(*s, true);
        break;
    }
    return DefPresentedHostedEditProc(s, hwnd, msg, wParam, lParam);
}

} // namespace pulse

// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "../common/windows_compat.h"
#include "system_ctx_settings.h"
#include "../ui/file_operation_dialog.h"
#include "system_ctx_apply.h"
#include "app_state.h"
#include "app_commands.h"
#include "app_navigation.h"
#include "app_runtime.h"
#include "about_info.h"
#include "system_ctx_model.h"
#include "../common/localization.h"

#include <cmath>
#include <filesystem>
#include <utility>

namespace pulse {
namespace {

int PopupSystemContextMenu(AppState& s, std::vector<ui::FluentMenuItem> items) {
    if (!EnsureMenu(s)) return 0;
    s.menu->SetTheme(s.darkMode, s.accentColor);
    return s.menu->TrackPopup(SettingsPopupPoint(s), std::move(items));
}

std::wstring SystemContextProgramFolder(const std::wstring& file) {
    return file.empty() ? std::wstring() : std::filesystem::path(file).parent_path().wstring();
}

void ToggleSystemContextPulseRow(AppState& s, int row) {
    s.settings.SystemCtx().TogglePulseRow(row);
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

void OpenSystemContextProgramFolder(AppState& s, const std::wstring& file) {
    const auto folder = SystemContextProgramFolder(file);
    if (!folder.empty()) NewTab(s, folder);
}

void ShowSystemContextRowMenu(AppState& s, int row) {
    auto& model = s.settings.SystemCtx();
    const auto key = model.RowRegistryPath(row);
    const auto file = model.RowFile(row);
    const auto pulse_key = model.RowPulseKey(row);
    const auto folder = SystemContextProgramFolder(file);
    const auto view = model.View();
    const bool ready = view && view->state == ui::SysCtxView::State::Ready;
    std::vector<ui::FluentMenuItem> items;
    auto add = [&](int command, const wchar_t* text, bool enabled) {
        ui::FluentMenuItem item;
        item.command = command;
        item.text = text;
        item.enabled = enabled;
        items.push_back(std::move(item));
    };
    add(1, l10n::Get(l10n::StringId::SysCtxCopyRegistryPath).c_str(), !key.empty());
    add(2, l10n::Get(l10n::StringId::SysCtxCopyProgramPath).c_str(), !file.empty());
    add(3, l10n::Get(l10n::StringId::SysCtxOpenProgramFolderNewTab).c_str(), !folder.empty());
    if (!pulse_key.empty()) {
        items.back().separator_after = true;
        add(4, l10n::Get(l10n::StringId::SysCtxHideOnlyInPulse).c_str(), ready);
        items.back().checked = model.RowPulseHidden(row);
    }
    if (model.RowDeletable(row)) {
        items.back().separator_after = true;
        add(5, model.RowDeleting(row)
            ? l10n::Get(l10n::StringId::SysCtxKeepIt).c_str()
            : l10n::Get(l10n::StringId::SysCtxDeleteLeftoverOnApplyChanges).c_str(), ready);
    }
    const int command = PopupSystemContextMenu(s, std::move(items));
    if (command == 1) app::CopyTextToClipboard(s.hwnd, key);
    else if (command == 2) app::CopyTextToClipboard(s.hwnd, file);
    else if (command == 3 && !folder.empty()) NewTab(s, folder);
    else if (command == 4) ToggleSystemContextPulseRow(s, row);
    else if (command == 5) {
        model.DeleteRow(row);
        InvalidateRect(s.hwnd, nullptr, FALSE);
    }
}

void RestoreSystemContextChanges(AppState& s) {
    ui::ConfirmDialogSpec spec;
    spec.title = l10n::Pick(L"还原系统右键菜单", L"Restore system context menu");
    spec.message = l10n::Get(l10n::StringId::SysCtxRestoreSessionChanges);
    spec.confirm_text = l10n::Pick(L"全部还原", L"Restore all");
    spec.cancel_text = l10n::Get(l10n::StringId::Cancel);
    spec.cancel_is_default = true;
    if (ui::ShowConfirmDialog(s.hwnd, spec, s.darkMode, s.accentColor)) s.settings.SystemCtx().RestoreAll();
}

} // namespace

void HandleSystemContextAction(AppState& s, int index) {
    auto& model = s.settings.SystemCtx();
    if (index == ui::kSysCtxLocalLayer) {
        OpenSettingsTab(s, 2);
        return;
    }
    if (index == ui::kSysCtxDetailPulse) {
        ToggleSystemContextPulseRow(s, -1);
        return;
    }
    if (index == ui::kSysCtxLog) {
        const auto directory = model.DataDirectory();
        if (!directory.empty()) NewTab(s, directory);
        return;
    }
    if (index >= ui::kSysCtxRemoveBase) {
        model.DeleteRow(index - ui::kSysCtxRemoveBase);
        InvalidateRect(s.hwnd, nullptr, FALSE);
        return;
    }
    if (index >= ui::kSysCtxSlowSkipBase) {
        if (index >= ui::kSysCtxMarkRestoreBase) model.RestoreMarkRow(index - ui::kSysCtxMarkRestoreBase);
        else if (index >= ui::kSysCtxSlowToggleBase) model.ToggleSlowRow(index - ui::kSysCtxSlowToggleBase);
        else model.QueueSlowSkip(index - ui::kSysCtxSlowSkipBase);
        InvalidateRect(s.hwnd, nullptr, FALSE);
        return;
    }
    if (index >= ui::kSysCtxPreviewBase) {
        const int item = index - ui::kSysCtxPreviewBase;
        const auto vm = BuildVm(s, false);
        const auto bounds = D2D1::RectF(0, 0, static_cast<float>(s.compositor.Width()),
                                       static_cast<float>(s.compositor.Height()));
        POINT point{};
        GetCursorPos(&point);
        ScreenToClient(s.hwnd, &point);
        const float top = s.renderer.SysCtxPreviewItemTop(vm, bounds, item);
        if (std::isnan(top)) return;
        model.BeginPreviewDrag(item, static_cast<float>(point.y), static_cast<float>(point.y) - top);
        if (model.PreviewDragItem() >= 0) SetCapture(s.hwnd);
        InvalidateRect(s.hwnd, nullptr, FALSE);
        return;
    }
    if (index >= ui::kSysCtxMoreBase) {
        ShowSystemContextRowMenu(s, index - ui::kSysCtxMoreBase);
        return;
    }
    if (index == ui::kSysCtxDetailCopy) {
        app::CopyTextToClipboard(s.hwnd, model.RowRegistryPath(-1));
        return;
    }
    if (index == ui::kSysCtxDetailFolder) {
        OpenSystemContextProgramFolder(s, model.RowFile(-1));
        return;
    }
    if (index == ui::kSysCtxDetailDelete) model.DeleteRow(-1);
    else if (index == ui::kSysCtxClean) model.DeleteSceneLeftovers();
    else if (index == ui::kSysCtxRestoreAll) RestoreSystemContextChanges(s);
    else if (index == ui::kSysCtxRefresh) model.Refresh();
    else if (index == ui::kSysCtxApply) {
        if (ApplySystemContextChanges(model, s.ctxMenuPrefs)) s.context_menu.InvalidateCaches();
    } else if (index == ui::kSysCtxDiscard) model.DiscardPending();
    else if (index == ui::kSysCtxUndo) model.Undo();
    else if (index == ui::kSysCtxTabPreview || index == ui::kSysCtxTabDetail)
        model.SetSideTab(index == ui::kSysCtxTabDetail ? 1 : 0);
    else if (index == ui::kSysCtxDetailSwitch) model.ToggleRow(-1);
    else if (index == ui::kSysCtxOverview) model.ShowOverview();
    else if (index >= ui::kSysCtxSelectBase) model.SelectRow(index - ui::kSysCtxSelectBase);
    else if (index >= ui::kSysCtxRowBase) model.ToggleRow(index - ui::kSysCtxRowBase);
    else if (index >= ui::kSysCtxSceneBase) model.SelectScene(index - ui::kSysCtxSceneBase);
    else if (index >= ui::kSysCtxSubBase) model.SelectSub(index - ui::kSysCtxSubBase);
    else if (index >= ui::kSysCtxFilterBase) model.SetFilter(index - ui::kSysCtxFilterBase);
    const auto vm = BuildVm(s, false);
    const float maximum = s.renderer.SettingsMaxScroll(vm, static_cast<float>(s.compositor.Width()),
                                                       static_cast<float>(s.compositor.Height()));
    s.settings.SetScroll(s.settings.scroll(), maximum);
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

} // namespace pulse

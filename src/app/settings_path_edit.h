// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "app_hosted_edit.h"
#include "settings_input.h"
#include "../ui/dialog_keyboard.h"
#include "../ui/edit_host.h"
#include "../ui/edit_composition.h"

namespace pulse {
template<auto SubmitPath, int FirstId>
LRESULT CALLBACK SettingsPathEditProc(HWND edit, UINT msg, WPARAM key, LPARAM param, UINT_PTR, DWORD_PTR ref) {
    auto& state = *reinterpret_cast<AppState*>(ref);
    ui::TrackDialogEditComposition(edit, msg);
    if (msg == WM_NCHITTEST && (GetFocus() != edit || ui::EditSurfaceOpacity(edit) == 0)) return HTTRANSPARENT;
    if (msg == WM_KILLFOCUS) {
        state.compositor.SetEditOpacity(edit, 0.0f);
        InvalidateRect(state.hwnd, nullptr, FALSE);
    }
    if (!ui::DialogEditComposing(edit)) {
        if (msg == WM_KEYDOWN) {
            if ((key == VK_TAB || key == VK_PRIOR || key == VK_NEXT) &&
                HandleSettingsKey(state, key, param)) return 0;
            if (key == VK_RETURN) {
                SubmitPath(state, GetDlgCtrlID(edit) - FirstId);
                return 0;
            }
            if (key == VK_ESCAPE) { SetFocus(state.hwnd); return 0; }
        }
        if (msg == WM_CHAR && (key == VK_TAB || key == VK_RETURN || key == VK_ESCAPE)) return 0;
        if (HandleHostedEditShortcut(state, msg, key, param)) return 0;
    }
    if (msg == WM_MOUSEWHEEL) return SendMessageW(state.hwnd, msg, key, param);
    const auto text = ui::ChildEditColor(ui::ChildEditTextColor(state.darkMode));
    const auto background = ui::ChildEditColor(ui::ChildEditBackColor(state.darkMode));
    auto* format = state.compositor.TextFormat();
    LRESULT result = 0;
    if (ui::HandleChildEditMessage(state.compositor, format, text, background,
            ui::ChildEditBackBrush(state.editBrush), edit, msg, key, param, result)) return result;
    return ui::DefPresentedChildEditProc(state.compositor, format, text, background, edit, msg, key, param);
}

inline void PlaceSettingsPathEditor(AppState& state, HWND edit, D2D1_RECT_F field, const D2D1_RECT_F& content, bool settled) {
    const bool visible = settled && field.top >= content.top && field.bottom <= content.bottom &&
        field.left >= content.left && field.right <= content.right;
    // During the page transition, the composited settings surface carries the draft text.
    const BYTE opacity = visible ? 255 : 0;
    if (ui::EditSurfaceOpacity(edit) != opacity) state.compositor.SetEditOpacity(edit, visible ? 1.0f : 0.0f);
    field.left += 3 * state.scale;
    field.right -= 3 * state.scale;
    PlaceHostedEdit(edit, state.hwnd, field, state.scale, 7, 7);
}

} // namespace pulse

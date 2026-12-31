// SPDX-License-Identifier: Apache-2.0
#include "shortcut_settings_ui.h"
#include "app_internal.h"
#include "command_catalog.h"
#include "context_menu.h"
#include "settings_input.h"
#include "settings_path_edit.h"
#include <algorithm>
#include <cwctype>

namespace pulse::app {
namespace {
std::wstring GroupName(const CommandDescriptor& descriptor) {
    if (IsMouseGesture(descriptor.shortcut.key)) return l10n::Pick(L"鼠标操作", L"Mouse actions");
    using A = CommandAvailability;
    switch (descriptor.availability) {
    case A::Entries: return l10n::Pick(L"选择", L"Selection");
    case A::View: return l10n::Pick(L"视图", L"View");
    case A::Always: return l10n::Pick(L"窗口与工具", L"Window and tools");
    default: return l10n::Pick(L"文件操作", L"File operations");
    }
}
std::wstring ShortcutTitle(const CommandDescriptor& descriptor) {
    switch (descriptor.command) {
    case CmdNewWindow: return l10n::Pick(L"新建窗口", L"New window");
    case CmdRefreshAlternate: return l10n::Pick(L"刷新（备用）", L"Refresh (alternate)");
    case CmdNewFolderAlternate: return l10n::Pick(L"新建文件夹（备用）", L"New folder (alternate)");
    case CmdRenameNext: return l10n::Pick(L"重命名下一项", L"Rename next item");
    case CmdRenamePrevious: return l10n::Pick(L"重命名上一项", L"Rename previous item");
    case CmdDragHoverTab: return l10n::Pick(L"拖动文件时切换标签页", L"Switch tabs while dragging");
    case CmdDoubleOpenWindow: return l10n::Pick(L"在新窗口打开文件夹", L"Open folder in new window");
    default: return l10n::Get(descriptor.label);
    }
}
std::wstring Lower(std::wstring value) {
    std::transform(value.begin(), value.end(), value.begin(), [](wchar_t c) {
        return static_cast<wchar_t>(std::towlower(c));
    });
    return value;
}

bool UsedByGlobalSearch(const AppPrefs& prefs, const CommandShortcut& shortcut) {
    const unsigned modifiers = (shortcut.ctrl ? MOD_CONTROL : 0) |
        (shortcut.shift ? MOD_SHIFT : 0) | (shortcut.alt ? MOD_ALT : 0);
    return shortcut.key && prefs.global_search_enabled && prefs.global_search_key == shortcut.key &&
        prefs.global_search_modifiers == modifiers;
}
}

std::vector<CommandShortcutOverride> ShortcutBindingsFor(const AppPrefs& prefs) {
    // Preserve existing assignments, including global search keys that previously
    // weren't checked against hard-coded navigation shortcuts.
    auto overrides = prefs.command_shortcuts;
    for (const int command : {CmdNewWindow, CmdNewTab, CmdTabClose, CmdBack, CmdRefreshAlternate,
                              CmdNewFolderAlternate, CmdRenameNext, CmdRenamePrevious}) {
        if (std::ranges::any_of(overrides, [=](const auto& entry) { return entry.command == command; })) continue;
        const auto shortcut = FindCommandDescriptor(command)->shortcut;
        if (UsedByGlobalSearch(prefs, shortcut) || std::ranges::any_of(overrides, [&](const auto& entry) {
                return entry.shortcut == shortcut && FindCommandDescriptor(entry.command);
            })) overrides.push_back({command, {}});
    }
    return NormalizeCommandShortcuts(overrides);
}

void LoadShortcutBindings(AppPrefs& prefs) {
    prefs.command_shortcuts = ShortcutBindingsFor(prefs);
    ConfigureCommandShortcuts(prefs.command_shortcuts);
}

std::vector<ui::ShortcutSettingsRow> BuildShortcutSettingsRows(
    std::span<const CommandShortcutOverride> overrides, std::wstring_view filter) {
    std::vector<ui::ShortcutSettingsRow> rows;
    const auto needle = Lower(std::wstring(filter));
    const std::wstring groups[] = {l10n::Pick(L"文件操作", L"File operations"),
        l10n::Pick(L"选择", L"Selection"), l10n::Pick(L"视图", L"View"),
        l10n::Pick(L"窗口与工具", L"Window and tools"), l10n::Pick(L"鼠标操作", L"Mouse actions")};
    for (const auto& group : groups) for (const auto& descriptor : GetShortcutCatalog()) {
        if (GroupName(descriptor) != group) continue;
        ui::ShortcutSettingsRow row;
        row.command = descriptor.command;
        row.mouse = IsMouseGesture(descriptor.shortcut.key);
        row.title = ShortcutTitle(descriptor);
        row.binding = CommandShortcutText(EffectiveCommandShortcut(descriptor.command, overrides));
        row.group = group;
        row.customized = std::any_of(overrides.begin(), overrides.end(), [&](const auto& entry) {
            return entry.command == descriptor.command;
        });
        if (!needle.empty() && Lower(row.title + L" " + row.binding + L" " + row.group).find(needle) == std::wstring::npos) continue;
        rows.push_back(std::move(row));
    }
    return rows;
}

void PopulateShortcutSettings(ui::WindowViewModel& vm, const AppPrefs& prefs, std::wstring_view filter) {
    vm.settings_shortcuts = BuildShortcutSettingsRows(prefs.command_shortcuts, filter);
    vm.settings_shortcut_filter = filter;
}
} // namespace pulse::app

namespace pulse {
namespace {
std::wstring BindingError(AppState& state, int command, const app::CommandShortcut& shortcut,
                          std::span<const app::CommandShortcutOverride> overrides) {
    if (app::UsedByGlobalSearch(state.appPrefs, shortcut))
        return l10n::Pick(L"此组合键已用于全局搜索。", L"This combination is assigned to global search.");
    int conflict = 0;
    const auto result = app::ValidateCommandShortcut(command, shortcut, overrides, &conflict);
    if (result == app::ShortcutBindingResult::Reserved)
        return l10n::Pick(L"此组合键由系统或导航保留。", L"This combination is reserved for the system or navigation.");
    if (result == app::ShortcutBindingResult::Conflict) {
        const auto* descriptor = app::FindCommandDescriptor(conflict);
        return std::wstring(l10n::Pick(L"已用于：", L"Assigned to: ")) +
            (descriptor ? app::ShortcutTitle(*descriptor) : L"");
    }
    return result == app::ShortcutBindingResult::Success ? std::wstring() :
        std::wstring(l10n::Pick(L"请输入有效组合键。", L"Enter a valid key combination."));
}

D2D1_RECT_F ShortcutWindow(const AppState& state) {
    return D2D1::RectF(0, 0, static_cast<float>(state.compositor.Width()), static_cast<float>(state.compositor.Height()));
}

D2D1_RECT_F ShortcutBounds(AppState& state, const ui::WindowViewModel& vm, int action, int command) {
    for (const auto& target : state.renderer.SettingsControls(vm, ShortcutWindow(state)))
        if (target.region == ui::HitTestResult::SettingsShortcut && target.index == action && target.sub_index == command)
            return target.control_bounds;
    return {};
}

void FinishFilter(AppState& state, int) { SetFocus(state.hwnd); }

void FocusShortcutFilter(AppState& state) {
    auto& edit = state.shortcut_filter_edit;
    if (!edit) {
        edit = CreateHostedEdit(state, SettingsPathEditProc<FinishFilter, 0>);
        if (!edit) return;
        SendMessageW(edit, EM_SETLIMITTEXT, 256, 0);
    }
    CancelScrollAnimation(state);
    state.settings.SetScroll(0, 0);
    SetWindowTextW(edit, state.settings.shortcut_filter().c_str());
    const auto vm = BuildVm(state, false);
    PlaceSettingsPathEditor(state, edit, ShortcutBounds(state, vm, ui::ShortcutFilter, -1),
        state.renderer.SettingsContentBounds(vm, ShortcutWindow(state)), !state.renderer.SettingsContentTransitionPending());
    ShowWindow(edit, SW_SHOWNA);
    SetFocus(edit);
    SendMessageW(edit, EM_SETSEL, 0, -1);
}

std::optional<app::CommandShortcut> ChooseMouseGesture(AppState& state, const app::CommandDescriptor& descriptor) {
    if (!EnsureMenu(state)) return {};
    const auto& overrides = state.appPrefs.command_shortcuts;
    const auto current = app::EffectiveCommandShortcut(descriptor.command, overrides);
    std::vector<ui::FluentMenuItem> items;
    std::vector<app::CommandShortcut> choices;
    for (unsigned mask = 0; mask < 8; ++mask) {
        const app::CommandShortcut gesture{descriptor.shortcut.key, (mask & 1) != 0,
                                          (mask & 2) != 0, (mask & 4) != 0};
        const auto result = app::ValidateCommandShortcut(descriptor.command, gesture, overrides);
        if (result == app::ShortcutBindingResult::Reserved) continue;
        choices.push_back(gesture);
        ui::FluentMenuItem item;
        item.command = static_cast<int>(choices.size());
        item.text = app::CommandShortcutText(gesture);
        item.enabled = result == app::ShortcutBindingResult::Success;
        item.radio = gesture == current;
        item.radio_group = true;
        items.push_back(std::move(item));
    }
    state.menu->SetTheme(state.darkMode, state.accentColor);
    const auto bounds = ShortcutBounds(state, BuildVm(state, false), ui::ShortcutEdit, descriptor.command);
    if (bounds.right <= bounds.left) return {};
    RECT anchor{static_cast<LONG>(std::lround(bounds.left)), static_cast<LONG>(std::lround(bounds.top)),
                static_cast<LONG>(std::lround(bounds.right)), static_cast<LONG>(std::lround(bounds.bottom))};
    MapWindowPoints(state.hwnd, nullptr, reinterpret_cast<POINT*>(&anchor), 2);
    const int selected = state.menu->TrackDropdown(anchor, std::move(items));
    if (selected <= 0 || static_cast<size_t>(selected) > choices.size()) return {};
    return choices[static_cast<size_t>(selected - 1)];
}

void SaveShortcuts(AppState& state, std::vector<app::CommandShortcutOverride> next) {
    const auto previous = state.appPrefs.command_shortcuts;
    state.appPrefs.command_shortcuts = std::move(next);
    if (!state.appPrefs.Save()) {
        state.appPrefs.command_shortcuts = previous;
        state.notification_toast.ShowError(state.hwnd, l10n::Pick(L"快捷键", L"Shortcuts"),
            l10n::Pick(L"快捷键保存失败。", L"Could not save shortcuts."));
        return;
    }
    app::ConfigureCommandShortcuts(state.appPrefs.command_shortcuts);
    state.core.windows.ForEach([](HWND hwnd, AppState&) { InvalidateRect(hwnd, nullptr, FALSE); });
}
}

void LayoutShortcutFilter(AppState& state) {
    const HWND edit = state.shortcut_filter_edit;
    if (!edit) return;
    const auto& vm = state.hitTestVm;
    if (GetFocus() != edit || !vm.settings_open || vm.settings_page != 10) {
        if (GetFocus() == edit) SetFocus(state.hwnd);
        if (IsWindowVisible(edit)) ShowWindow(edit, SW_HIDE);
        return;
    }
    const auto field = ShortcutBounds(state, vm, ui::ShortcutFilter, -1);
    const auto content = state.renderer.SettingsContentBounds(vm, ShortcutWindow(state));
    if (field.top < content.top || field.bottom > content.bottom) {
        SetFocus(state.hwnd);
        ShowWindow(edit, SW_HIDE);
        return;
    }
    PlaceSettingsPathEditor(state, edit, field, content, !state.renderer.SettingsContentTransitionPending());
}

bool SyncShortcutFilter(AppState& state, HWND edit) {
    if (!edit || edit != state.shortcut_filter_edit) return false;
    wchar_t text[257]{};
    GetWindowTextW(edit, text, ARRAYSIZE(text));
    CancelScrollAnimation(state);
    state.settings.SetShortcutFilter(text);
    state.hitTestVmValid = false;
    InvalidateRect(state.hwnd, nullptr, FALSE);
    return true;
}

bool CaptureShortcutKey(AppState& state, unsigned key, unsigned modifiers) {
    const int command = state.settings.shortcut_capture();
    if (!command) return false;
    if (!IsSettingsTab(ActiveTab(state)) || state.settings.page() != 10) {
        state.settings.BeginShortcutCapture(0);
        return false;
    }
    if (key == VK_CONTROL || key == VK_SHIFT || key == VK_MENU || key == VK_LWIN || key == VK_RWIN ||
        (key >= VK_LSHIFT && key <= VK_RMENU)) return true;
    if (key != VK_ESCAPE) {
        const app::CommandShortcut shortcut{key, (modifiers & MOD_CONTROL) != 0,
            (modifiers & MOD_SHIFT) != 0, (modifiers & MOD_ALT) != 0};
        auto next = state.appPrefs.command_shortcuts;
        const std::wstring error = modifiers & MOD_WIN ? l10n::Pick(L"不支持 Windows 键。", L"Windows key combinations are not supported.")
                                                      : BindingError(state, command, shortcut, next);
        if (!error.empty()) {
            state.notification_toast.ShowError(state.hwnd, l10n::Pick(L"快捷键", L"Shortcuts"), error);
            return true;
        }
        if (app::SetCommandShortcut(next, command, shortcut) != app::ShortcutBindingResult::Success) return true;
        SaveShortcuts(state, std::move(next));
    }
    state.settings.BeginShortcutCapture(0);
    state.hitTestVmValid = false;
    InvalidateRect(state.hwnd, nullptr, FALSE);
    return true;
}

void HandleShortcutSettingsAction(AppState& state, int action, int command) {
    if (action == ui::ShortcutFilter) {
        FocusShortcutFilter(state);
    } else if (action == ui::ShortcutClearFilter) {
        state.settings.SetShortcutFilter({});
        FocusShortcutFilter(state);
    } else {
        auto next = state.appPrefs.command_shortcuts;
        const auto* descriptor = app::FindCommandDescriptor(command);
        if (action != ui::ShortcutResetAll && !descriptor) return;
        if (action == ui::ShortcutResetAll) {
            next.clear();
            for (const auto& item : app::GetShortcutCatalog()) {
                const auto error = BindingError(state, item.command, item.shortcut, next);
                if (!error.empty()) {
                    state.notification_toast.ShowError(state.hwnd, l10n::Pick(L"快捷键", L"Shortcuts"), error);
                    return;
                }
            }
        } else if (action == ui::ShortcutRemove) {
            if (app::SetCommandShortcut(next, command, {}) != app::ShortcutBindingResult::Success) return;
        } else if (action == ui::ShortcutReset) {
            app::ResetCommandShortcut(next, command);
            const auto error = BindingError(state, command, descriptor->shortcut, next);
            if (!error.empty()) {
                state.notification_toast.ShowError(state.hwnd, app::ShortcutTitle(*descriptor), error);
                return;
            }
        } else if (action == ui::ShortcutEdit && app::IsMouseGesture(descriptor->shortcut.key)) {
            const auto gesture = ChooseMouseGesture(state, *descriptor);
            if (!gesture) return;
            next = state.appPrefs.command_shortcuts;
            if (app::SetCommandShortcut(next, command, *gesture) != app::ShortcutBindingResult::Success) return;
        } else if (action == ui::ShortcutEdit) {
            SetFocus(state.hwnd);
            state.settings.BeginShortcutCapture(command);
            state.hitTestVmValid = false;
            InvalidateRect(state.hwnd, nullptr, FALSE);
            return;
        } else return;
        SaveShortcuts(state, std::move(next));
    }
    state.hitTestVmValid = false;
    InvalidateRect(state.hwnd, nullptr, FALSE);
}
} // namespace pulse

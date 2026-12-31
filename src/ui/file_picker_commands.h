// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "fluent_menu.h"
#include "../common/file_shortcuts.h"
#include "../common/localization.h"

#include <array>

namespace pulse::ui {

enum class PickerCommand {
    None, New, Cut, Copy, Paste, Rename, Recycle, Refresh,
    Open, NewFolder, NewFile, NewText, CopyPath, Properties, Undo, SelectAll, HistoryBack
};

inline constexpr std::array kPickerToolbar{
    PickerCommand::New, PickerCommand::Cut, PickerCommand::Copy, PickerCommand::Paste,
    PickerCommand::Rename, PickerCommand::Recycle
};

struct PickerBinding {
    PickerCommand command;
    KeyChord chord;
};

struct PickerShortcuts {
    std::vector<PickerBinding> bindings{
        {PickerCommand::Cut, file_keys::Cut},
        {PickerCommand::Copy, file_keys::Copy},
        {PickerCommand::Paste, file_keys::Paste},
        {PickerCommand::Rename, file_keys::Rename},
        {PickerCommand::Recycle, file_keys::Delete},
        {PickerCommand::Refresh, file_keys::Refresh},
        {PickerCommand::NewFolder, file_keys::NewFolder},
        {PickerCommand::CopyPath, file_keys::CopyPath},
        {PickerCommand::Properties, file_keys::Properties},
        {PickerCommand::Undo, file_keys::Undo},
        {PickerCommand::SelectAll, file_keys::SelectAll},
        {PickerCommand::HistoryBack, file_keys::Back},
        {PickerCommand::NewFolder, file_keys::NewFolderAlternate},
        {PickerCommand::Refresh, file_keys::RefreshAlternate},
    };

    PickerCommand Lookup(KeyChord chord) const;
    std::wstring Label(PickerCommand command) const;
};

struct PickerCommandInfo {
    l10n::StringId label;
    const wchar_t* glyph;
    bool ellipsis = false;
};

struct PickerCommandState {
    bool ready = false;
    bool in_folder = false;
    size_t selected = 0;
    bool has_clipboard = false;
    bool can_undo = false;
};

PickerCommandInfo PickerCommandPresentation(PickerCommand command);
bool PickerCommandEnabled(PickerCommand command, const PickerCommandState& state);
std::vector<FluentMenuItem> PickerNewMenu(const PickerShortcuts& shortcuts = {});
std::vector<FluentMenuItem> PickerContextMenu(const PickerCommandState& state, const PickerShortcuts& shortcuts = {});
std::wstring PromptPickerName(HWND owner, PickerCommand command, bool dark, D2D1_COLOR_F accent);

} // namespace pulse::ui

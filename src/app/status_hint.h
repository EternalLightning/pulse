// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "command_catalog.h"
#include "context_menu.h"

namespace pulse::app {

inline std::wstring ContextStatusHint(const CommandContext& context, bool query_search, bool preview) {
    using I = l10n::StringId;
    if (context.read_only) return l10n::Get(I::StatusHintReadonly);
    if (context.archive_view) return {};

    const auto shortcut = [&](int command) {
        return IsCommandEnabled(command, context)
            ? CommandShortcutText(EffectiveCommandShortcut(command)) : std::wstring{};
    };
    if (query_search) {
        const auto key = shortcut(CmdAdvancedSearch);
        return key.empty() ? std::wstring{} : l10n::Format(I::StatusHintSearch, key.c_str());
    }
    if (!context.selected_count)
        return context.filesystem_folder ? l10n::Get(I::StatusHintIdle) : std::wstring{};

    std::wstring hint;
    const auto append = [&](const std::wstring& key, I label) {
        if (key.empty()) return;
        if (!hint.empty()) hint += L"    ";
        hint += key + L" " + l10n::Get(label);
    };
    if (context.recycle_selection) {
        hint = l10n::Get(I::StatusHintRecycle);
        append(shortcut(CmdDelete), I::PermanentDelete);
    } else if (context.selected_count == 1) {
        hint = l10n::Get(I::StatusHintSelected);
        if (preview) append(l10n::Pick(L"空格", L"Space"), I::Preview);
        if (!context.shell_selection) append(shortcut(CmdRename), I::Rename);
    } else if (!context.shell_selection) {
        append(shortcut(CmdBatchRename), I::BatchRename);
    }
    return hint;
}

} // namespace pulse::app

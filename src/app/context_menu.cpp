// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

// context_menu.cpp — See context_menu.h.
#include "context_menu.h"
#include "../ui/file_view_menu.h"
#include "app_model.h"
#include "text_compare_selection.h"
#include "../common/localization.h"
#include "../common/path_utils.h"
#include "../common/display_path.h"
#include "../fs/fs_enum.h"
#include "../ipc/ctx_menu_util.h"
#include <windows.h>
#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <string_view>
#include <unordered_set>

namespace pulse::app {

namespace {

// Segoe Fluent Icons codepoints (same font strategy as ui_renderer.cpp).
constexpr const wchar_t* kGlyphOpen = L"\xE8E5";
constexpr const wchar_t* kGlyphCut = L"\xE8C6";
constexpr const wchar_t* kGlyphCopy = L"\xE8C8";
constexpr const wchar_t* kGlyphPaste = L"\xE77F";
constexpr const wchar_t* kGlyphDelete = L"\xE74D";
constexpr const wchar_t* kGlyphRename = L"\xE8AC";
constexpr auto kGlyphProperties = ui::command_icons::kPropertiesGlyph;
constexpr const wchar_t* kGlyphTerminal = L"\xE756";
constexpr const wchar_t* kGlyphLink = L"\xE71B";
constexpr const wchar_t* kGlyphUndo = L"\xE7A7";
constexpr const wchar_t* kGlyphNewFolder = L"\xE8F4";
constexpr const wchar_t* kGlyphNewFile = L"\xE8A5";
constexpr const wchar_t* kGlyphFolder = L"\xE8B7";
constexpr const wchar_t* kGlyphOpenInNewTab = L"\xE8A7";
constexpr const wchar_t* kGlyphSearch = L"\xE721";
constexpr const wchar_t* kGlyphTag = L"\xE8EC";
constexpr const wchar_t* kGlyphRecycle = L"\xE75C";
constexpr const wchar_t* kGlyphSelectAll = L"\xE8B3";

ui::FluentMenuItem Item(int cmd, const wchar_t* text, const wchar_t* glyph,
                        const wchar_t* shortcut = nullptr, bool enabled = true) {
    ui::FluentMenuItem it;
    it.command = cmd;
    it.text = text;
    it.glyph = glyph;
    if (shortcut) {
        const int binding = cmd == CmdCopyFullPath ? CmdCopyPath : cmd;
        it.shortcut = FindCommandDescriptor(binding)
            ? CommandShortcutText(EffectiveCommandShortcut(binding)) : shortcut;
    }
    it.enabled = enabled;
    return it;
}

ui::FluentMenuItem UndoItem(bool can_undo, const std::wstring& undo_label) {
    auto it = Item(CmdUndo,
        can_undo && !undo_label.empty() ? undo_label.c_str()
                                        : l10n::Get(l10n::StringId::Undo).c_str(),
        kGlyphUndo, L"Ctrl+Z", can_undo);
    it.separator_after = false;
    return it;
}

ui::FluentMenuItem CopyPathItem(bool show_shortcut = true) {
    using S = l10n::StringId;
    auto item = Item(CmdCopyPath, l10n::Get(S::CopyPath).c_str(), ui::command_icons::kCopyPathGlyph);
    item.children = {
        Item(CmdCopyFullPath, l10n::Get(S::CopyFullPath).c_str(), L"", show_shortcut ? L"Ctrl+Shift+C" : nullptr),
        Item(CmdCopyContainingFolder, l10n::Get(S::CopyContainingFolder).c_str(), L""),
        Item(CmdCopyFileName, l10n::Get(S::CopyFileName).c_str(), L""),
        Item(CmdCopyFileStem, l10n::Get(S::CopyFileStem).c_str(), L""),
        Item(CmdCopyFileExtension, l10n::Get(S::CopyFileExtension).c_str(), L""),
    };
    return item;
}

std::wstring CopyPathPart(int command, const CopyPathTarget& target) {
    if (command == CmdCopyFullPath) return path::StripExtendedPathPrefix(target.path);
    if (target.path.empty() || fs::IsVirtualPath(target.path) ||
        path::IsDriveRootPath(target.path)) return {};

    std::filesystem::path full(path::StripExtendedPathPrefix(target.path));
    while (!full.has_filename() && full.has_relative_path()) full = full.parent_path();
    if (command == CmdCopyContainingFolder) {
        const auto parent = full.parent_path();
        if (!full.has_filename() || (fs::IsUncPath(target.path) && parent == full.root_path())) return {};
        return parent.native();
    }

    const auto name = full.filename();
    const auto extension = target.directory ? std::filesystem::path{} : name.extension();
    if (command == CmdCopyFileName) return name.native();
    if (command == CmdCopyFileStem) return extension.native().size() > 1 ? name.stem().native() : name.native();
    if (command == CmdCopyFileExtension && extension.native().size() > 1) return extension.native();
    return {};
}

} // namespace

void ConfigureCopyPathMenu(std::vector<ui::FluentMenuItem>& items,
                           std::span<const CopyPathTarget> targets) {
    const auto item = std::ranges::find(items, CmdCopyPath, &ui::FluentMenuItem::command);
    if (item == items.end()) return;
    for (auto& child : item->children) {
        child.enabled = std::ranges::any_of(targets, [&](const auto& target) {
            return !CopyPathPart(child.command, target).empty();
        });
    }
    item->enabled = std::ranges::any_of(item->children, &ui::FluentMenuItem::enabled);
}

std::wstring CopyPathMenuText(int command, std::span<const CopyPathTarget> targets) {
    std::wstring text;
    for (const auto& target : targets) {
        const auto part = CopyPathPart(command, target);
        if (part.empty()) continue;
        if (!text.empty()) text += L"\r\n";
        text += part;
    }
    return text;
}

void OrganizeItemMenu(std::vector<ui::FluentMenuItem>& items) {
    const auto rank = [](const ui::FluentMenuItem& item) {
        if (item.command == CmdNone && !item.quick_swatches.empty() &&
            std::all_of(item.quick_swatches.begin(), item.quick_swatches.end(), [](const auto& swatch) {
                return swatch.command == CmdCut || swatch.command == CmdCopy ||
                    swatch.command == CmdDelete || swatch.command == CmdRename;
            })) return 0;
        switch (item.command) {
        case CmdOpen: return 10;
        case CmdOpenInNewTab: return 11;
        case CmdOpenShortcutLocation: case CmdOpenPath: return 12;
        case CmdOpenTerminal: return 13;
        case CmdBatchRename: return 20;
        case CmdDisplayAlias: return 20;
        case CmdCopyPath: return 21;
        case CmdCopyToTarget: return 22;
        case CmdMoveToTarget: return 23;
        case CmdNewFolderWithSelection: return 24;
        case CmdUngroupFolder: return 25;
        case CmdUndo: return 26;
        case CmdSelectTextCompare: return 30;
        case CmdCompareSelectedText: return 31;
        case CmdViewRecentChanges: return 32;
        case CmdNone:
            if (!item.children.empty() && item.children.front().command >= CmdArchiveAdd &&
                item.children.front().command <= CmdArchiveCrc32) return 33;
            return 50;
        case CmdPinQuickAccess: case CmdUnpinQuickAccess: return 40;
        case CmdPinWorkspace: return 41;
        case CmdPinNetwork: return 42;
        case CmdTags: return item.quick_swatches.empty() ? 44 : 43;
        case CmdEjectDrive: return 59;
        case CmdProperties: return 60;
        default: return 50;
        }
    };
    std::stable_sort(items.begin(), items.end(), [&](const auto& a, const auto& b) {
        return rank(a) < rank(b);
    });
    for (size_t index = 0; index < items.size(); ++index)
        items[index].separator_after = index + 1 < items.size() &&
            rank(items[index]) / 10 != rank(items[index + 1]) / 10;
}

std::vector<ui::FluentMenuItem> BuildItemMenu(bool can_undo, const std::wstring& undo_label,
                                              bool folder) {
    std::vector<ui::FluentMenuItem> items;
    items.push_back(Item(CmdOpen, l10n::Get(l10n::StringId::Open).c_str(), kGlyphOpen, L"Enter"));

    // 剪切/复制/重命名/删除 live on their shortcuts; collapse them into one
    // icon-button row (like the tag swatch strip) to make room for the
    // Explorer verbs merged below.
    ui::FluentMenuItem strip;
    strip.command = CmdNone; // row itself does nothing; buttons carry commands
    strip.enabled = true;
    strip.quick_swatches = {
        { CmdCut,    {}, false, false, kGlyphCut },
        { CmdCopy,   {}, false, false, kGlyphCopy },
        { CmdRename, {}, false, false, kGlyphRename },
        { CmdDelete, {}, false, false, kGlyphDelete },
    };
    for (auto& button : strip.quick_swatches) {
        const auto action = BuildCommandMenuItem(button.command, {});
        button.tooltip = action.text;
        if (!action.shortcut.empty()) button.tooltip += L"  " + action.shortcut;
    }
    strip.separator_after = true;
    items.push_back(std::move(strip));

    if (folder)
        items.push_back(Item(CmdOpenInNewTab, l10n::Get(l10n::StringId::OpenNewTab).c_str(), kGlyphOpenInNewTab));
    items.push_back(CopyPathItem());
    items.push_back(Item(CmdOpenTerminal, l10n::Get(l10n::StringId::OpenTerminalHere).c_str(), kGlyphTerminal));
    items.push_back(Item(CmdProperties, l10n::Get(l10n::StringId::Properties).c_str(), kGlyphProperties, L"Alt+Enter"));
    items.back().separator_after = true;
    items.push_back(Item(CmdPinWorkspace, l10n::Get(l10n::StringId::PinWorkspace).c_str(), kGlyphFolder));
    items.push_back(Item(CmdPinNetwork, l10n::Get(l10n::StringId::PinNetwork).c_str(), kGlyphLink));
    items.back().separator_after = true;
    items.push_back(Item(CmdTags, l10n::Get(l10n::StringId::TagsEllipsis).c_str(), kGlyphTag));
    items.back().separator_after = true;
    items.push_back(UndoItem(can_undo, undo_label));
    OrganizeItemMenu(items);
    return items;
}

void RestrictDriveItemMenu(std::vector<ui::FluentMenuItem>& items, bool single_drive) {
    const auto blocked = [single_drive](int command) {
        return command == CmdCut || command == CmdCopy || command == CmdDelete ||
            command == CmdBatchRename || (command == CmdRename && !single_drive);
    };
    std::erase_if(items, [&](ui::FluentMenuItem& item) {
        const bool had_swatches = !item.quick_swatches.empty();
        std::erase_if(item.quick_swatches, [&](const auto& swatch) { return blocked(swatch.command); });
        return blocked(item.command) || (had_swatches && item.quick_swatches.empty() && item.text.empty());
    });
}

void AppendEjectDriveCommand(std::vector<ui::FluentMenuItem>& items, bool optical_drive) {
    if (optical_drive)
        items.push_back(Item(CmdEjectDrive, l10n::Get(l10n::StringId::EjectDrive).c_str(),
                             ui::command_icons::kEjectGlyph));
}

std::wstring TerminalMenuPath(const Tab& tab, bool background) {
    if (tab.current_path.starts_with(L"pulse:archive:") ||
        tab.current_path.starts_with(L"pulse:recycle")) return {};
    const auto filesystem = [](const std::wstring& path) {
        return !path.empty() && !fs::IsVirtualPath(path);
    };
    if (background || tab.SelectedCount() == 0)
        return filesystem(tab.current_path) ? tab.current_path : std::wstring{};
    const int index = tab.selected_index;
    if (!tab.snapshot || index < 0 || static_cast<size_t>(index) >= tab.EntryCount() ||
        !tab.IsSelected(index)) return {};
    const auto entry = tab.EntryAt(static_cast<size_t>(index));
    if (entry.change_record_only || !entry.recycle_path.empty()) return {};
    const bool resolved_link = !entry.link_target.empty();
    const bool directory = resolved_link ? entry.link_target_is_dir : entry.is_dir;
    std::wstring path = resolved_link ? entry.link_target : entry.full_path;
    if (path.empty()) {
        if (!filesystem(tab.current_path)) return {};
        path = tab.current_path;
        if (!path.ends_with(L"\\")) path += L"\\";
        path += entry.name;
    }
    if (!filesystem(path)) return {};
    return directory ? path : fs::ParentPath(path);
}

std::wstring RecentChangesMenuPath(const Tab& tab, bool background) {
    auto filesystem = [](const std::wstring& path) { return !path.empty() && !fs::IsVirtualPath(path); };
    if (background) return filesystem(tab.current_path) ? tab.current_path : std::wstring{};
    if (!tab.snapshot) return {};
    const auto selected = tab.SelectedIndices();
    if (selected.size() != 1 || selected[0] < 0 ||
        static_cast<size_t>(selected[0]) >= tab.EntryCount()) return {};
    const auto& entry = tab.EntryAt(static_cast<size_t>(selected[0]));
    if (entry.change_record_only || !entry.recycle_path.empty()) return {};
    if (!entry.link_target.empty())
        return entry.link_target_is_dir && filesystem(entry.link_target) ? entry.link_target : std::wstring{};
    if (!entry.is_dir) return {};
    if (!entry.full_path.empty()) return filesystem(entry.full_path) ? entry.full_path : std::wstring{};
    if (!filesystem(tab.current_path)) return {};
    auto path = tab.current_path;
    if (!path.ends_with(L"\\")) path += L"\\";
    return path + entry.name;
}

void AppendRecentChangesCommand(std::vector<ui::FluentMenuItem>& items,
                                const std::wstring& path, bool enabled) {
    if (!enabled || path.empty() || fs::IsVirtualPath(path)) return;
    auto item = Item(CmdViewRecentChanges, l10n::Get(l10n::StringId::ChangeView).c_str(), L"\xE81C");
    const auto pins = std::ranges::find(items, CmdPinWorkspace, &ui::FluentMenuItem::command);
    if (pins != items.begin() && pins != items.end()) {
        item.separator_after = (pins - 1)->separator_after;
        (pins - 1)->separator_after = false;
    }
    items.insert(pins, std::move(item));
}

std::wstring TextCompareMenuPath(const Tab& tab) {
    if (!tab.snapshot || tab.current_path.starts_with(L"pulse:archive:") ||
        tab.current_path.starts_with(L"pulse:recycle")) return {};
    const auto indices = tab.SelectedIndices();
    if (indices.size() != 1 || indices[0] < 0 ||
        static_cast<size_t>(indices[0]) >= tab.EntryCount()) return {};
    const auto entry = tab.EntryAt(static_cast<size_t>(indices[0]));
    if (entry.is_dir || entry.change_record_only || !entry.recycle_path.empty()) return {};
    std::wstring path = entry.full_path;
    if (path.empty()) {
        if (fs::IsVirtualPath(tab.current_path)) return {};
        path = tab.current_path;
        if (!path.ends_with(L"\\")) path += L"\\";
        path += entry.name;
    }
    return IsTextCompareFile(path) ? path : std::wstring{};
}

void AppendTextCompareCommands(std::vector<ui::FluentMenuItem>& items,
                               bool enabled, const std::wstring& path, bool has_source) {
    if (!enabled || !IsTextCompareFile(path)) return;
    auto where = items.begin() + (items.empty() ? 0 : 1);
    where = items.insert(where, Item(CmdSelectTextCompare,
        l10n::Get(l10n::StringId::TextCompareSelect).c_str(), L"\xE8A5"));
    if (has_source) items.insert(where + 1, Item(CmdCompareSelectedText,
        l10n::Get(l10n::StringId::TextCompareWithSelected).c_str(), L"\xE8AB"));
}

std::vector<ui::FluentMenuItem> BuildRecycleItemMenu(bool can_undo,
                                                     const std::wstring& undo_label) {
    std::vector<ui::FluentMenuItem> items;
    items.push_back(Item(CmdRestoreRecycle, l10n::Get(l10n::StringId::Restore).c_str(), kGlyphUndo));
    items.push_back(Item(CmdDelete, l10n::Get(l10n::StringId::PermanentDelete).c_str(), kGlyphDelete, L"Del"));
    items.back().separator_after = true;
    items.push_back(CopyPathItem());
    items.back().separator_after = true;
    items.push_back(UndoItem(can_undo, undo_label));
    return items;
}

std::vector<ui::FluentMenuItem> BuildRecycleBackgroundMenu(bool can_undo,
                                                           const std::wstring& undo_label,
                                                           bool can_empty) {
    std::vector<ui::FluentMenuItem> items;
    items.push_back(Item(CmdEmptyRecycle, l10n::Get(l10n::StringId::EmptyRecycleBin).c_str(),
                         kGlyphRecycle, nullptr, can_empty));
    items.back().separator_after = true;
    items.push_back(UndoItem(can_undo, undo_label));
    return items;
}

std::vector<ui::FluentMenuItem> BuildRecyclePlaceMenu(bool can_empty) {
    std::vector<ui::FluentMenuItem> items;
    items.push_back(Item(CmdOpenRecycle, l10n::Get(l10n::StringId::Open).c_str(), kGlyphOpen));
    items.push_back(Item(CmdEmptyRecycle, l10n::Get(l10n::StringId::EmptyRecycleBin).c_str(),
                         kGlyphRecycle, nullptr, can_empty));
    return items;
}


std::vector<ui::FluentMenuItem> BuildBackgroundMenu(bool can_paste, bool can_undo,
                                                    const std::wstring& undo_label,
                                                    bool can_paste_shortcut, bool can_paste_as_file) {
    std::vector<ui::FluentMenuItem> items;
    auto create = Item(CmdNewMenu, l10n::Get(l10n::StringId::New).c_str(), ui::command_icons::kNewItemGlyph);
    create.children = BuildNewMenu();
    create.live_update = true;
    items.push_back(std::move(create));
    items.push_back(Item(CmdPaste, l10n::Get(l10n::StringId::Paste).c_str(), kGlyphPaste, L"Ctrl+V", can_paste));
    if (can_paste_shortcut)
        items.push_back(Item(CmdPasteShortcut, l10n::Get(l10n::StringId::PasteShortcut).c_str(), kGlyphLink));
    if (can_paste_as_file)
        items.push_back(Item(CmdPasteAsFile, l10n::Get(l10n::StringId::PasteAsFileAction).c_str(), kGlyphNewFile));
    items.push_back(UndoItem(can_undo, undo_label));
    items.back().separator_after = true;
    auto select = Item(CmdNone, l10n::Get(l10n::StringId::SelectionMenu).c_str(), kGlyphSelectAll);
    for (int command : {CmdSelectAll, CmdInvertSelection, CmdSelectWildcard})
        select.children.push_back(BuildCommandMenuItem(command, {.has_entries = true}));
    items.push_back(std::move(select));
    items.back().separator_after = true;
    items.push_back(CopyPathItem());
    items.push_back(Item(CmdOpenTerminal, l10n::Get(l10n::StringId::OpenTerminalHere).c_str(), kGlyphTerminal));
    items.back().separator_after = true;
    items.push_back(Item(CmdPinWorkspace, l10n::Get(l10n::StringId::PinWorkspace).c_str(), kGlyphFolder));
    items.push_back(Item(CmdPinNetwork, l10n::Get(l10n::StringId::PinNetwork).c_str(), kGlyphLink));
    return items;
}

std::vector<ui::FluentMenuItem> BuildHomeBackgroundMenu() {
    return {Item(CmdRefresh, l10n::Get(l10n::StringId::Refresh).c_str(), L"\xE72C", L"F5")};
}

std::vector<ui::FluentMenuItem> BuildBreadcrumbMenu(bool filesystem, bool drive, bool optical_drive) {
    std::vector<ui::FluentMenuItem> items;
    items.push_back(Item(CmdOpenInNewTab, l10n::Get(l10n::StringId::OpenNewTab).c_str(), kGlyphOpenInNewTab));
    items.push_back(Item(CmdOpen, l10n::Get(l10n::StringId::Open).c_str(), kGlyphOpen));
    items.back().separator_after = true;
    items.push_back(CopyPathItem(false));
    if (filesystem) {
        if (!drive) {
            items.push_back(Item(CmdCopy, l10n::Get(l10n::StringId::Copy).c_str(), kGlyphCopy));
            items.back().separator_after = true;
        }
        items.push_back(Item(CmdOpenTerminal, l10n::Get(l10n::StringId::OpenTerminalHere).c_str(), kGlyphTerminal));
        AppendEjectDriveCommand(items, drive && optical_drive);
        items.push_back(Item(CmdProperties, l10n::Get(l10n::StringId::Properties).c_str(), kGlyphProperties));
    }
    return items;
}

std::vector<ui::FluentMenuItem> BuildSortMenu(const BackgroundViewOptions& options) {
    auto items = ui::BuildFileSortChoices(options.sort_column, options.sort_direction, CmdSortName,
                                          options.can_sort, options.show_path, options.indexed_search, options.secondary_sort);
    if (options.flat_view.value_or(false)) {
        for (auto& item : items) {
            if (item.command == CmdSortPath) item.text = l10n::Get(l10n::StringId::AdvSearchLocation);
        }
        return items;
    }
    items.back().separator_after = true;
    struct FolderSortRow { int command; int value; l10n::StringId label; };
    constexpr FolderSortRow folder_rows[] = {
        { CmdFolderSortTop, 0, l10n::StringId::MenuFolderSortTop },
        { CmdFolderSortFollow, 1, l10n::StringId::MenuFolderSortFollow },
        { CmdFolderSortMixed, 2, l10n::StringId::MenuFolderSortMixed },
    };
    for (const auto& row : folder_rows) {
        auto child = Item(row.command, l10n::Get(row.label).c_str(), L"", nullptr, options.can_sort);
        child.radio_group = true;
        child.radio = options.can_sort && options.folder_sort == row.value;
        items.push_back(std::move(child));
    }
    return items;
}

void AppendBackgroundViewCommands(std::vector<ui::FluentMenuItem>& items,
                                  const BackgroundViewOptions& options) {
    auto view = Item(CmdNone, l10n::Get(l10n::StringId::View).c_str(), L"\xE8A9");
    view.children = BuildViewMenu(options.view_mode, options.flat_view);
    auto sort = Item(CmdNone, l10n::Get(l10n::StringId::SortBy).c_str(), L"\xE8CB", nullptr, options.can_sort);
    sort.children = BuildSortMenu(options);
    auto group = Item(CmdNone, l10n::Get(l10n::StringId::GroupBy).c_str(), L"\xF168", nullptr, options.can_sort);
    group.children = BuildGroupingMenu(options.group_mode, options.group_direction, options.can_sort,
        options.file_groups);
    auto refresh = Item(CmdRefresh, l10n::Get(l10n::StringId::Refresh).c_str(), L"\xE72C", L"F5");
    const auto selection = std::ranges::find_if(items, [](const auto& row) {
        return !row.children.empty() && row.children.front().command == CmdSelectAll;
    });
    refresh.separator_after = selection == items.end();
    items.insert(selection == items.end() ? items.begin() : selection,
        { std::move(view), std::move(sort), std::move(group), std::move(refresh) });
    if (options.filesystem) {
        if (!items.empty()) items.back().separator_after = true;
        items.push_back(Item(CmdFolderProperties,
            l10n::Get(l10n::StringId::Properties).c_str(), kGlyphProperties));
    }
}

std::vector<ui::FluentMenuItem> BuildNewMenu() {
    std::vector<ui::FluentMenuItem> items;
    items.push_back(Item(CmdNewFolder, l10n::Get(l10n::StringId::Folder).c_str(), kGlyphNewFolder, L"F7"));
    items.push_back(Item(CmdNewFile, l10n::Get(l10n::StringId::File).c_str(), kGlyphNewFile));
    items.push_back(Item(CmdNewTextFile, l10n::Get(l10n::StringId::TextDocument).c_str(), kGlyphNewFile));
    for (auto& item : items) item.text += L"…";
    return items;
}

std::vector<ui::FluentMenuItem> BuildDirectorySyncMenu(const CommandContext& context) {
    return {
        BuildCommandMenuItem(CmdSyncLeftToRight, context),
        BuildCommandMenuItem(CmdSyncRightToLeft, context),
        BuildCommandMenuItem(CmdSyncNewerBothWays, context),
    };
}

std::vector<ui::FluentMenuItem> BuildSplitMenu(int current_preset, const CommandContext& context) {
    struct Row {
        int cmd;
        const wchar_t* shortcut;
        l10n::StringId label;
        ui::fluent::MenuPictogram pictogram;
    };
    static constexpr Row kRows[] = {
        { CmdLayoutSingle,        L"Ctrl+1", l10n::StringId::LayoutSingle,     ui::fluent::MenuPictogram::LayoutSingle },
        { CmdLayoutTwoVertical,   L"Ctrl+2", l10n::StringId::LayoutVertical,   ui::fluent::MenuPictogram::LayoutSideBySide },
        { CmdLayoutTwoHorizontal, nullptr,   l10n::StringId::LayoutHorizontal, ui::fluent::MenuPictogram::LayoutStacked },
        { CmdLayoutThree,         L"Ctrl+3", l10n::StringId::LayoutThree,      ui::fluent::MenuPictogram::LayoutThree },
        { CmdLayoutFourGrid,      L"Ctrl+4", l10n::StringId::LayoutFour,       ui::fluent::MenuPictogram::LayoutFour },
    };
    std::vector<ui::FluentMenuItem> items;
    for (const auto& row : kRows) {
        auto it = Item(row.cmd, l10n::Get(row.label).c_str(), L"", row.shortcut);
        it.radio_group = true;
        it.radio = (row.cmd - CmdLayoutSingle == current_preset);
        it.pictogram = row.pictogram;
        items.push_back(std::move(it));
    }
    if (context.side_by_side) {
        items.back().separator_after = true;
        items.push_back(BuildCommandMenuItem(CmdLinkedBrowsing, context));
        using S = l10n::StringId;
        auto compare = Item(CmdNone, l10n::Get(S::PaneCompare).c_str(), L"", nullptr,
            context.can_compare_panes || context.comparing_panes || context.comparison_ready);
        auto add = [&](int cmd, S label, bool enabled, bool checked = false) {
            auto item = Item(cmd, l10n::Get(label).c_str(), L"", nullptr, enabled);
            item.checked = checked;
            compare.children.push_back(std::move(item));
        };
        const bool active = context.comparing_panes || context.comparison_ready;
        add(CmdCompareMetadata, S::PaneCompareMetadata, context.can_compare_panes,
            active && !context.comparison_content);
        add(CmdCompareContent, S::PaneCompareContent, context.can_compare_panes,
            active && context.comparison_content);
        if (active) {
            compare.children.back().separator_after = true;
            if (context.comparison_ready) {
                add(CmdCompareDifferencesOnly, S::PaneCompareOnly, true, context.differences_only);
                add(CmdCompareSelect, S::PaneCompareSelect, true);
            }
            add(CmdCompareClear, context.comparing_panes ? S::PaneCompareCancel : S::PaneCompareClear, true);
        }
        items.push_back(std::move(compare));
        auto sync = BuildCommandMenuItem(CmdDirectorySync, context);
        sync.children = BuildDirectorySyncMenu(context);
        items.push_back(std::move(sync));
    }
    return items;
}

std::vector<ui::FluentMenuItem> BuildGroupingMenu(ui::GroupMode mode,
                                                ui::SortDirection direction, bool enabled,
                                                std::optional<FileGroupsMenuState> state) {
    auto items = ui::BuildFileGroupingChoices(mode, direction, CmdGroupAuto, CmdGroupAscending, CmdGroupDescending, enabled);
    if (state) {
        items.back().separator_after = true;
        items.push_back(Item(CmdExpandFileGroups, l10n::Get(l10n::StringId::FileGroupsExpandAll).c_str(),
            L"\xE70D", nullptr, enabled && *state != FileGroupsMenuState::Expanded));
        items.push_back(Item(CmdCollapseFileGroups, l10n::Get(l10n::StringId::FileGroupsCollapseAll).c_str(),
            L"\xE70E", nullptr, enabled && *state != FileGroupsMenuState::Collapsed));
    }
    return items;
}

std::vector<ui::FluentMenuItem> BuildViewMenu(ui::ViewMode current_mode,
                                            std::optional<bool> flat_view,
                                            std::optional<bool> terminal_panel) {
    auto items = ui::BuildFileViewChoices(current_mode, CmdViewBase, CmdPhotoViewBase);
    if (flat_view || terminal_panel) items.back().separator_after = true;
    if (flat_view) {
        auto item = Item(CmdFlatView, l10n::Get(l10n::StringId::FlatView).c_str(), L"");
        item.checked = *flat_view;
        item.toggle = true;
        item.live_update = true;
        items.push_back(std::move(item));
    }
    if (terminal_panel) {
        auto item = BuildCommandMenuItem(CmdTerminalPanel, {.terminal_panel_open = *terminal_panel});
        if (!item.shortcut.empty()) item.tooltip = item.text + L"  " + item.shortcut;
        item.shortcut.clear();
        item.glyph.clear();
        item.live_update = true;
        items.push_back(std::move(item));
    }
    return items;
}

static std::wstring DisplayPath(const std::wstring& path) {
    return pulse::path::FriendlyPathText(path);
}

static std::wstring FolderTitle(const std::wstring& path) {
    if (path.empty()) return l10n::Get(l10n::StringId::ThisPc).c_str();
    std::wstring shown = DisplayPath(path);
    std::wstring_view v = shown;
    if (v.size() > 1 && v.back() == L'\\') v.remove_suffix(1);
    auto pos = v.find_last_of(L"\\/");
    if (pos != std::wstring_view::npos && pos + 1 < v.size())
        return std::wstring(v.substr(pos + 1));
    return std::wstring(v);
}

static bool ContainsI(std::wstring hay, std::wstring needle) {
    for (auto& c : hay) c = static_cast<wchar_t>(std::towlower(c));
    for (auto& c : needle) c = static_cast<wchar_t>(std::towlower(c));
    return needle.empty() || hay.find(needle) != std::wstring::npos;
}

static void TrimInPlace(std::wstring& s) {
    const auto start = s.find_first_not_of(L" \t");
    if (start == std::wstring::npos) {
        s.clear();
        return;
    }
    const auto end = s.find_last_not_of(L" \t");
    s = s.substr(start, end - start + 1);
}

OmnibarQuery ParseOmnibarQuery(const std::wstring& query, bool project_only) {
    OmnibarQuery q;
    q.needle = query;
    if (project_only) {
        q.kind = OmnibarQuery::Kind::Project;
        TrimInPlace(q.needle);
        return q;
    }
    if (!q.needle.empty()) {
        const wchar_t c = q.needle[0];
        if (c == L'>') {
            q.kind = OmnibarQuery::Kind::Command;
            q.prefix = L'>';
            q.needle.erase(0, 1);
        } else if (c == L'?' || c == L'/') {
            q.kind = OmnibarQuery::Kind::Search;
            q.prefix = c;
            q.needle.erase(0, 1);
        }
    }
    TrimInPlace(q.needle);
    return q;
}

bool LooksLikeFilesystemPath(const std::wstring& text) {
    std::wstring t = text;
    TrimInPlace(t);
    if (t.size() >= 2) {
        const wchar_t drive = t[0];
        const bool letter = (drive >= L'A' && drive <= L'Z') || (drive >= L'a' && drive <= L'z');
        if (letter && t[1] == L':') return true;
        if (t[0] == L'\\' && t[1] == L'\\') return true;
    }
    return t.find(L'\\') != std::wstring::npos;
}

std::vector<ui::FluentMenuItem> BuildCommandPalette(const std::vector<std::wstring>& recent_paths) {
    return BuildCommandPalette(L"", recent_paths, {}, false);
}

std::vector<ui::FluentMenuItem> BuildCommandPalette(const std::wstring& query,
                                                    const std::vector<std::wstring>& recent_paths,
                                                    const std::vector<index::Hit>& hits,
                                                    bool project_only,
                                                    size_t total,
                                                    const std::wstring& current_path,
                                                    const CommandContext& context,
                                                    const model::DisplayAliasSnapshot& aliases) {
    std::vector<ui::FluentMenuItem> items;
    const OmnibarQuery parsed = ParseOmnibarQuery(query, project_only);
    const std::wstring& needle = parsed.needle;
    const bool command_mode = parsed.kind == OmnibarQuery::Kind::Command;
    const bool search_mode = parsed.kind == OmnibarQuery::Kind::Search;
    const bool path_like = parsed.kind == OmnibarQuery::Kind::Mixed &&
                           LooksLikeFilesystemPath(needle);
    if (!project_only && !search_mode && !path_like) {
        for (const auto& descriptor : GetCommandCatalog()) {
            auto item = BuildCommandMenuItem(descriptor.command, context);
            if (ContainsI(item.text, needle)) items.push_back(std::move(item));
        }
    }
    std::unordered_set<std::wstring> seen_paths;
    const bool has_content = index::QueryHasContent(index::ParseQuery(needle));
    if (!command_mode && (!hits.empty() || total > 0 || has_content)) {
        if (!items.empty()) items.back().separator_after = true;
        for (size_t i = 0; i < hits.size() && i < 48; ++i) {
            items.push_back(Item(CmdIndexBase + static_cast<int>(i),
                hits[i].name.c_str(), hits[i].is_dir ? kGlyphFolder : kGlyphNewFile));
            const auto alias = model::FindDisplayAlias(aliases, hits[i].path);
            if (!alias.empty()) items.back().text = alias;
            items.back().shortcut = DisplayPath(hits[i].path);
            items.back().shortcut_inline = true;
            const std::wstring n = fs::NormalizePath(hits[i].path);
            if (!n.empty()) seen_paths.insert(n);
        }
        if (!needle.empty() && !project_only) {
            if (!items.empty()) items.back().separator_after = true;
            wchar_t count[64];
            swprintf_s(count, l10n::Get(l10n::StringId::SearchCount).c_str(), total);
            items.push_back(Item(CmdSearchAll,
                l10n::Get(has_content ? l10n::StringId::SearchContentResults
                                      : l10n::StringId::ShowAllResults).c_str(),
                kGlyphSearch, count));
        }
    }

    const std::wstring current_n = current_path.empty() ? L"" : fs::NormalizePath(current_path);
    constexpr size_t kMaxRecent = 6;
    size_t recent_added = 0;
    bool recent_sep = false;
    for (size_t i = 0; i < recent_paths.size() && recent_added < kMaxRecent; ++i) {
        const std::wstring n = fs::NormalizePath(recent_paths[i]);
        if (n.empty() || !seen_paths.insert(n).second) continue;
        if (!current_n.empty() && n == current_n) continue;
        const std::wstring title = FolderTitle(recent_paths[i]);
        if (!ContainsI(title, needle) && !ContainsI(recent_paths[i], needle) &&
            !ContainsI(DisplayPath(recent_paths[i]), needle))
            continue;
        if (!recent_sep) {
            if (!items.empty()) items.back().separator_after = true;
            recent_sep = true;
        }
        items.push_back(Item(CmdRecentBase + static_cast<int>(i), title.c_str(), kGlyphFolder));
        items.back().text = title;
        items.back().badge_text = l10n::Get(l10n::StringId::HistoryPath);
        ++recent_added;
    }
    return items;
}

std::wstring UniqueChildName(const std::wstring& dir, const std::wstring& base,
                             const std::wstring& ext) {
    auto exists = [&](const std::wstring& name) {
        std::wstring full = dir;
        if (!full.empty() && full.back() != L'\\') full += L'\\';
        full += name;
        return pulse::path::Exists(full);
    };
    std::wstring candidate = base + ext;
    for (int i = 2; exists(candidate); ++i) {
        candidate = base + L" (" + std::to_wstring(i) + L")" + ext;
    }
    return candidate;
}

} // namespace pulse::app

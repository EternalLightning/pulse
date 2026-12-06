// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "fluent_menu.h"
#include "command_icons.h"
#include "sort_types.h"
#include "view_layout.h"
#include "../common/localization.h"

namespace pulse::ui {

inline FluentMenuItem FileOrderMenuItem(int command, l10n::StringId label, bool selected, bool enabled) {
    FluentMenuItem row;
    row.command = command;
    row.text = l10n::Get(label);
    row.enabled = enabled;
    row.radio_group = true;
    row.radio = selected;
    return row;
}

inline constexpr SortColumn kFileSortColumns[] = {
    SortColumn::Name, SortColumn::Mtime, SortColumn::Type, SortColumn::Size, SortColumn::Path
};
inline constexpr GroupMode kFileGroupModes[] = {
    GroupMode::Auto, GroupMode::None, GroupMode::DateModified, GroupMode::Type, GroupMode::Size
};

inline std::vector<FluentMenuItem> BuildFileSortChoices(SortColumn column, SortDirection direction,
    int command_base, bool enabled = true, bool show_path = false, bool indexed_search = false) {
    using I = l10n::StringId;
    constexpr I labels[] = {I::ColumnName, I::ColumnModified, I::ColumnType, I::ColumnSize, I::ColumnPath};
    std::vector<FluentMenuItem> items;
    for (int i = 0; i < (show_path ? 5 : 4); ++i) {
        const auto field = kFileSortColumns[i];
        items.push_back(FileOrderMenuItem(command_base + i, labels[i], enabled && column == field,
            enabled && !(indexed_search && (field == SortColumn::Type || field == SortColumn::Path))));
    }
    items.back().separator_after = true;
    items.push_back(FileOrderMenuItem(command_base + 5, I::SortAscending, enabled && direction == SortDirection::Asc, enabled));
    items.push_back(FileOrderMenuItem(command_base + 6, I::SortDescending, enabled && direction == SortDirection::Desc, enabled));
    return items;
}

inline std::vector<FluentMenuItem> BuildFileGroupingChoices(GroupMode mode, SortDirection direction,
    int command_base, int ascending_command, int descending_command, bool enabled = true) {
    using I = l10n::StringId;
    constexpr I labels[] = {I::GroupAuto, I::GroupNone, I::GroupDate, I::GroupType, I::GroupSize};
    std::vector<FluentMenuItem> items;
    for (int i = 0; i < 5; ++i)
        items.push_back(FileOrderMenuItem(command_base + i, labels[i], kFileGroupModes[i] == mode, enabled));
    items.back().separator_after = true;
    const bool can_order = enabled && mode != GroupMode::Auto && mode != GroupMode::None;
    items.push_back(FileOrderMenuItem(ascending_command, I::GroupAscending, direction == SortDirection::Asc, can_order));
    items.push_back(FileOrderMenuItem(descending_command, I::GroupDescending, direction == SortDirection::Desc, can_order));
    return items;
}

struct FileViewChoice {
    l10n::StringId label;
    const wchar_t* glyph;
    int size_icon = 0;
    int size_icon_filled = 0;
};
inline constexpr FileViewChoice kFileViewChoices[] = {
    {l10n::StringId::ViewExtraLarge, L"\xECA5", IDR_FILES_SIZE_EXTRA_LARGE_SVG, IDR_FILES_SIZE_EXTRA_LARGE_FILLED_SVG},
    {l10n::StringId::ViewLarge, L"\xECA5", IDR_FILES_SIZE_LARGE_SVG, IDR_FILES_SIZE_LARGE_FILLED_SVG},
    {l10n::StringId::MediumIcons, L"\xECA5", IDR_FILES_SIZE_MEDIUM_SVG, IDR_FILES_SIZE_MEDIUM_FILLED_SVG},
    {l10n::StringId::ViewSmall, L"\xECA5", IDR_FILES_SIZE_SMALL_SVG, IDR_FILES_SIZE_SMALL_FILLED_SVG},
    {l10n::StringId::ViewList, command_icons::kListViewGlyph},
    {l10n::StringId::ViewDetails, command_icons::kDetailsViewGlyph},
    {l10n::StringId::ViewTiles, command_icons::kTilesViewGlyph},
    {l10n::StringId::ViewContent, command_icons::kContentViewGlyph},
};

inline constexpr int kGridViewDefault = static_cast<int>(ViewMode::MediumIcons);
inline constexpr int kGridViewSizeCount = static_cast<int>(ViewMode::List);

inline std::vector<FluentMenuItem> BuildFileViewChoices(ViewMode current, int command_base) {
    const int selected = ViewModeIndex(current);
    const bool grid_selected = selected < kGridViewSizeCount;
    FluentMenuItem layout;
    layout.text = l10n::Pick(L"布局", L"Layout");
    layout.live_update = true;
    for (const auto mode : {ViewMode::Details, ViewMode::List, ViewMode::Tiles,
                            ViewMode::MediumIcons, ViewMode::Content}) {
        const int i = ViewModeIndex(mode);
        const auto& choice = kFileViewChoices[i];
        if (grid_selected ? i == kGridViewDefault : i == selected)
            layout.selected_choice = static_cast<int>(layout.choices.size());
        const int command = command_base + (grid_selected && i == kGridViewDefault ? selected : i);
        layout.choices.push_back({command, i == kGridViewDefault
            ? std::wstring(l10n::Pick(L"网格", L"Grid")) : l10n::Get(choice.label), choice.glyph});
    }
    std::vector<FluentMenuItem> items;
    items.push_back(std::move(layout));
    FluentMenuItem size;
    size.text = l10n::Pick(L"大小", L"Size");
    size.choice_slider = true;
    size.enabled = grid_selected;
    size.selected_choice = kGridViewSizeCount - 1 - (grid_selected ? selected : kGridViewDefault);
    size.live_update = true;
    for (int i = kGridViewSizeCount - 1; i >= 0; --i) {
        const auto& choice = kFileViewChoices[i];
        size.choices.push_back({command_base + i, l10n::Get(choice.label), {},
            choice.size_icon, choice.size_icon_filled});
    }
    items.push_back(std::move(size));
    return items;
}

} // namespace pulse::ui

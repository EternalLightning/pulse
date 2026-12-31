// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "../common/path_utils.h"
#include "tab_controller.h"
#include "tab_group_id.h"

#include "context_menu.h"
#include "../common/localization.h"

#include <algorithm>
#include <memory>

namespace pulse::app {

namespace {

const wchar_t* TabText(pulse::l10n::StringId id) {
    return pulse::l10n::Get(id).c_str();
}

using Text = pulse::l10n::StringId;

constexpr uint32_t kPalette[] = {
    0xE74856, 0xF7630C, 0xFFB900, 0x6CCB5F,
    0x00B7C3, 0x0078D4, 0x8661C5, 0xE3008C,
};

ui::FluentMenuItem MenuItem(int command, const wchar_t* text,
                            const wchar_t* glyph = nullptr) {
    ui::FluentMenuItem item;
    item.command = command;
    item.text = text;
    if (glyph) item.glyph = glyph;
    return item;
}

} // namespace

TabGroup* TabController::FindGroup(WindowTabs& tabs, int id) const {
    for (auto& group : tabs.tab_groups) {
        if (group.id == id) return &group;
    }
    return nullptr;
}

void TabController::Changed() const {
    if (callbacks_.invalidate) callbacks_.invalidate();
}

void TabController::LayoutChanged() const {
    if (callbacks_.layout_changed) callbacks_.layout_changed();
}

void TabController::WillChangeLayout() const {
    if (callbacks_.will_change_layout) callbacks_.will_change_layout();
}

void TabController::WillChangeTabStrip() const {
    if (callbacks_.will_change_tab_strip) callbacks_.will_change_tab_strip();
}

void TabController::ToggleGroupCollapse(WindowTabs& tabs, int group_id) {
    TabGroup* group = FindGroup(tabs, group_id);
    if (!group) return;
    WillChangeTabStrip();
    group->collapsed = !group->collapsed;
    if (group->collapsed && tabs.active < tabs.items.size() &&
        tabs.items[tabs.active]->tab_group == group_id) {
        const auto visible = [&](size_t index) {
            const int owner = tabs.items[index]->tab_group;
            if (owner == 0) return true;
            const TabGroup* candidate = FindGroup(tabs, owner);
            return !candidate || !candidate->collapsed;
        };
        const size_t current = tabs.active;
        size_t target = tabs.items.size();
        for (size_t i = current + 1; i < tabs.items.size(); ++i) {
            if (visible(i)) { target = i; break; }
        }
        if (target == tabs.items.size()) {
            for (size_t i = current; i-- > 0;) {
                if (visible(i)) { target = i; break; }
            }
        }
        if (target < tabs.items.size()) {
            WillChangeLayout();
            tabs.SwitchTab(target);
            LayoutChanged();
        }
    }
    Changed();
}

uint32_t TabController::FirstUnusedColor(const WindowTabs& tabs) const {
    for (uint32_t color : kPalette) {
        const bool used = std::any_of(tabs.tab_groups.begin(), tabs.tab_groups.end(),
            [color](const TabGroup& group) { return group.color_rgb == color; });
        if (!used) return color;
    }
    return kPalette[tabs.tab_groups.size() % std::size(kPalette)];
}

void TabController::CreateGroupAndEdit(WindowTabs& tabs, int tab_index, POINT screen_pt,
                                       ui::FluentMenu& menu) {
    if (tab_index < 0 || tab_index >= static_cast<int>(tabs.items.size())) return;
    if (tabs.items[static_cast<size_t>(tab_index)]->pinned) return;
    TabGroup group;
    group.id = AllocateTabGroupId(tabs);
    if (group.id == 0) return;
    group.color_rgb = FirstUnusedColor(tabs);
    WillChangeTabStrip();
    tabs.tab_groups.push_back(group);
    tabs.items[static_cast<size_t>(tab_index)]->tab_group = group.id;
    Changed();
    ShowGroupMenu(tabs, group.id, screen_pt, menu);
}

void TabController::ShowGroupMenu(WindowTabs& tabs, int group_id, POINT screen_pt,
                                  ui::FluentMenu& menu) {
    TabGroup* group = FindGroup(tabs, group_id);
    if (!group) return;
    const int id = group->id;
    menu.SetFilterPlaceholder(TabText(Text::TabGroupName));
    menu.SetInitialFilterText(group->name);
    menu.SetFilterMinWidth(260.0f);
    menu.SetHoverFirstOnOpen(false);
    const auto build = [&](const std::wstring&) {
        const TabGroup* current = FindGroup(tabs, id);
        std::vector<ui::FluentMenuItem> items;
        ui::FluentMenuItem colors;
        for (int i = 0; i < static_cast<int>(std::size(kPalette)); ++i) {
            ui::FluentMenuSwatch swatch;
            swatch.command = CmdTabColorBase + i;
            swatch.color = ui::HexColor(kPalette[i]);
            swatch.checked = current && current->color_rgb == kPalette[i];
            colors.quick_swatches.push_back(swatch);
        }
        colors.separator_after = true;
        items.push_back(std::move(colors));
        items.push_back(MenuItem(CmdTabGroupNewTab, TabText(Text::TabGroupNew)));
        items.push_back(MenuItem(CmdTabGroupUngroup, TabText(Text::TabUngroup)));
        items.push_back(MenuItem(CmdTabGroupClose, TabText(Text::TabGroupClose)));
        return items;
    };
    const int command = menu.TrackPopup(screen_pt, build(group->name), build);
    menu.SetFilterPlaceholder(TabText(Text::TabMenuSearch));
    if (!command && !menu.LastFilterCommitted()) return;
    if (auto* current = FindGroup(tabs, id); current && current->name != menu.LastFilterQuery()) {
        WillChangeTabStrip();
        current->name = menu.LastFilterQuery();
    }

    if (command >= CmdTabColorBase &&
        command < CmdTabColorBase + static_cast<int>(std::size(kPalette))) {
        if (TabGroup* current = FindGroup(tabs, id)) {
            current->color_rgb = kPalette[command - CmdTabColorBase];
        }
    } else if (command == CmdTabGroupNewTab) {
        int last_member = -1;
        for (int i = 0; i < static_cast<int>(tabs.items.size()); ++i) {
            if (tabs.items[static_cast<size_t>(i)]->tab_group == id) last_member = i;
        }
        if (last_member >= 0) {
            const Tab* folder = tabs.items[static_cast<size_t>(last_member)]->ActiveFolder();
            const std::wstring path = callbacks_.new_tab_path ? callbacks_.new_tab_path() :
                folder ? folder->current_path : pulse::path::DefaultNavigationRoot();
            WillChangeLayout();
            tabs.NewTabAt(static_cast<size_t>(last_member + 1), path);
            tabs.Active()->tab_group = id;
            LayoutChanged();
            if (callbacks_.load_tab) {
                if (Tab* created = tabs.Active()->ActiveFolder())
                    callbacks_.load_tab(*created);
            }
        }
    } else if (command == CmdTabGroupUngroup) {
        WillChangeTabStrip();
        RemoveGroup(tabs, id);
    } else if (command == CmdTabGroupClose) {
        WillChangeTabStrip();
        WillChangeLayout();
        bool canceled = false;
        for (int i = static_cast<int>(tabs.items.size()) - 1; i >= 0; --i) {
            const auto index = static_cast<size_t>(i);
            const auto& tab = *tabs.items[index];
            if (tab.tab_group != id || tab.pinned) continue;
            if (tabs.items.size() == 1) {
                callbacks_.close_window();
                canceled = tabs.items.size() == 1 && tabs.items.front()->tab_group == id;
                break;
            }
            if (!tabs.CloseTab(index)) {
                canceled = true;
                break;
            }
        }
        if (!canceled) RemoveGroup(tabs, id);
        LayoutChanged();
    }
    Changed();
}

void TabController::RemoveGroup(WindowTabs& tabs, int group_id) const {
    for (auto& tab : tabs.items) {
        if (tab->tab_group == group_id) tab->tab_group = 0;
    }
    tabs.tab_groups.erase(std::remove_if(tabs.tab_groups.begin(), tabs.tab_groups.end(),
        [group_id](const TabGroup& group) { return group.id == group_id; }),
        tabs.tab_groups.end());
}

void TabController::PruneEmptyGroups(WindowTabs& tabs) const {
    tabs.tab_groups.erase(std::remove_if(tabs.tab_groups.begin(), tabs.tab_groups.end(),
        [&](const TabGroup& group) {
            return std::none_of(tabs.items.begin(), tabs.items.end(),
                [&](const std::unique_ptr<LayoutTab>& tab) {
                    return tab->tab_group == group.id;
                });
        }), tabs.tab_groups.end());
}

bool TabController::CanCloseTab(const WindowTabs& tabs, size_t index) const {
    if (index >= tabs.items.size() || tabs.items[index]->pinned) return false;
    return tabs.items.size() > 1 || (callbacks_.close_window &&
        callbacks_.close_window_with_last_tab && callbacks_.close_window_with_last_tab());
}

void TabController::CloseTab(WindowTabs& tabs, size_t index) const {
    if (CanCloseTab(tabs, index)) CloseTabs(tabs, static_cast<int>(index), static_cast<int>(index));
}

void TabController::CloseTabs(WindowTabs& tabs, int first, int last, int except) const {
    WillChangeTabStrip();
    WillChangeLayout();
    for (int i = std::min(last, static_cast<int>(tabs.items.size()) - 1); i >= std::max(0, first); --i) {
        if (i == except || tabs.items[static_cast<size_t>(i)]->pinned) continue;
        if (tabs.items.size() == 1 && CanCloseTab(tabs, static_cast<size_t>(i))) {
            callbacks_.close_window();
            break;
        }
        if (!tabs.CloseTab(static_cast<size_t>(i))) break;
    }
    PruneEmptyGroups(tabs);
    LayoutChanged();
}

void TabController::TogglePin(WindowTabs& tabs, int index) {
    if (index < 0 || index >= static_cast<int>(tabs.items.size())) return;
    LayoutTab& tab = *tabs.items[static_cast<size_t>(index)];
    size_t first_unpinned = 0;
    while (first_unpinned < tabs.items.size() && tabs.items[first_unpinned]->pinned) {
        ++first_unpinned;
    }
    const bool pin = !tab.pinned;
    WillChangeTabStrip();
    if (pin) tab.tab_group = 0;
    tab.SetPinned(pin, kPalette[static_cast<size_t>(index) % std::size(kPalette)]);
    tabs.MoveTab(static_cast<size_t>(index),
                 pin ? first_unpinned : (first_unpinned > 0 ? first_unpinned - 1 : 0));
    PruneEmptyGroups(tabs);
    Changed();
}

void TabController::ShowTabMenu(WindowTabs& tabs, int tab_index, POINT screen_pt,
                                ui::FluentMenu& menu) {
    if (tab_index < 0 || tab_index >= static_cast<int>(tabs.items.size())) return;
    LayoutTab& tab = *tabs.items[static_cast<size_t>(tab_index)];
    std::vector<ui::FluentMenuItem> items;
    items.push_back(MenuItem(CmdTabNewRight, TabText(Text::TabNewRight), L"\xE710"));
    items.push_back(MenuItem(CmdTabDuplicate, TabText(Text::TabDuplicate), L"\xE8C8"));
    items.push_back(MenuItem(CmdTabRename,
        pulse::l10n::Get(pulse::l10n::StringId::TabRename).c_str(), L"\xE8AC"));
    ui::FluentMenuItem colors;
    colors.text = pulse::l10n::Get(pulse::l10n::StringId::TabColor);
    ui::FluentMenuItem palette;
    for (int i = 0; i < static_cast<int>(std::size(kPalette)); ++i) {
        ui::FluentMenuSwatch swatch;
        swatch.command = CmdTabColorBase + i;
        swatch.color = ui::HexColor(kPalette[i]);
        swatch.checked = tab.marker_rgb == kPalette[i];
        palette.quick_swatches.push_back(swatch);
    }
    colors.children.push_back(std::move(palette));
    colors.children.push_back(MenuItem(CmdTabColorNone,
        pulse::l10n::Get(pulse::l10n::StringId::TabColorNone).c_str()));
    items.push_back(std::move(colors));
    items.push_back(MenuItem(CmdTabPin,
        TabText(tab.pinned ? Text::TabUnpin : Text::TabPin), L"\xE718"));
    items.back().separator_after = true;
    if (!tab.pinned && tab.tab_group == 0) {
        items.push_back(MenuItem(CmdTabAddToNewGroup,
            TabText(tabs.tab_groups.empty() ? Text::TabCreateGroup : Text::TabNewGroup)));
        if (!tabs.tab_groups.empty()) {
            ui::FluentMenuItem join;
            join.text = TabText(Text::TabJoinGroup);
            for (size_t i = 0; i < tabs.tab_groups.size(); ++i) {
                auto child = MenuItem(CmdTabJoinGroupBase + static_cast<int>(i),
                    tabs.tab_groups[i].name.empty() ? TabText(Text::TabUnnamedGroup)
                                                    : tabs.tab_groups[i].name.c_str());
                join.children.push_back(std::move(child));
            }
            items.push_back(std::move(join));
        }
        items.back().separator_after = true;
    } else if (!tab.pinned) {
        items.push_back(MenuItem(CmdTabRemoveFromGroup, TabText(Text::TabRemoveGroup)));
        items.back().separator_after = true;
    }
    constexpr int stack_base = 0x10000;
    std::vector<const LayoutTab*> targets;
    if (callbacks_.can_stack && callbacks_.stack) {
        ui::FluentMenuItem stack;
        stack.text = l10n::Pick(L"上下分栏", L"Split top and bottom");
        stack.pictogram = ui::fluent::MenuPictogram::LayoutStacked;
        for (size_t i = 0; i < tabs.items.size(); ++i) {
            if (!callbacks_.can_stack(tab_index, i)) continue;
            if (std::any_of(tabs.tab_groups.begin(), tabs.tab_groups.end(), [&](const auto& group) {
                return group.collapsed && group.id == tabs.items[i]->tab_group;
            })) continue;
            const auto title = std::to_wstring(i + 1) + L"  " + LayoutTabTitle(*tabs.items[i]);
            stack.children.push_back(MenuItem(stack_base + static_cast<int>(targets.size()), title.c_str()));
            targets.push_back(tabs.items[i].get());
        }
        if (!targets.empty()) items.push_back(std::move(stack));
    }
    items.push_back(MenuItem(CmdTabClose, TabText(Text::TabClose), L"\xE711"));
    items.back().enabled = CanCloseTab(tabs, static_cast<size_t>(tab_index));
    items.push_back(MenuItem(CmdTabCloseOthers, TabText(Text::TabCloseOthers)));
    items.push_back(MenuItem(CmdTabCloseRight, TabText(Text::TabCloseRight)));

    const auto* source = &tab;
    const int command = menu.TrackPopup(screen_pt, std::move(items));
    if (static_cast<size_t>(tab_index) >= tabs.items.size() || tabs.items[tab_index].get() != source) return;
    if (command >= stack_base && static_cast<size_t>(command - stack_base) < targets.size()) {
        const auto* target = targets[command - stack_base];
        for (size_t i = 0; i < tabs.items.size(); ++i) {
            if (tabs.items[i].get() == target && callbacks_.can_stack(tab_index, i)) {
                WillChangeTabStrip();
                callbacks_.stack(tab_index, i);
                Changed();
                return;
            }
        }
        return;
    }
    if (command == CmdTabNewRight || command == CmdTabDuplicate) {
        const Tab* folder = tab.ActiveFolder();
        const Tab* current = tabs.Active() ? tabs.Active()->ActiveFolder() : nullptr;
        const std::wstring path = command == CmdTabDuplicate
            ? (folder ? folder->current_path : pulse::path::DefaultNavigationRoot())
            : (current ? current->current_path : pulse::path::DefaultNavigationRoot());
        WillChangeLayout();
        tabs.NewTabAt(static_cast<size_t>(tab_index) + 1, path);
        LayoutChanged();
        if (callbacks_.load_tab) {
            if (Tab* created = tabs.Active()->ActiveFolder())
                callbacks_.load_tab(*created);
        }
    } else if (command == CmdTabRename) {
        std::wstring draft = LayoutTabTitle(tab);
        menu.SetFilterPlaceholder(pulse::l10n::Get(pulse::l10n::StringId::TabNameHint));
        menu.SetInitialFilterText(draft);
        menu.SetFilterMinWidth(320.0f);
        const auto build = [&](const std::wstring& query) {
            draft = query;
            return std::vector<ui::FluentMenuItem>{
                MenuItem(CmdTabNameSave, pulse::l10n::Get(pulse::l10n::StringId::TabNameSave).c_str()),
                MenuItem(CmdTabNameReset, pulse::l10n::Get(pulse::l10n::StringId::TabNameReset).c_str())};
        };
        const int choice = menu.TrackPopup(screen_pt, build(draft), build);
        menu.SetFilterPlaceholder(TabText(Text::TabMenuSearch));
        menu.SetFilterMinWidth(0.0f);
        if (choice == CmdTabNameSave) {
            const size_t first = draft.find_first_not_of(L" \t\r\n");
            tab.title = first == std::wstring::npos ? L""
                : draft.substr(first, draft.find_last_not_of(L" \t\r\n") - first + 1);
        } else if (choice == CmdTabNameReset) {
            tab.title.clear();
        }
    } else if (command >= CmdTabColorBase && command < CmdTabColorBase + static_cast<int>(std::size(kPalette))) {
        tab.SetMarker(kPalette[command - CmdTabColorBase]);
    } else if (command == CmdTabColorNone) {
        tab.SetMarker(0);
    } else if (command == CmdTabPin) {
        TogglePin(tabs, tab_index);
        return;
    } else if (command == CmdTabAddToNewGroup) {
        CreateGroupAndEdit(tabs, tab_index, screen_pt, menu);
        return;
    } else if (command == CmdTabRemoveFromGroup) {
        WillChangeTabStrip();
        tab.tab_group = 0;
        NormalizeGroupRuns(tabs);
        PruneEmptyGroups(tabs);
    } else if (command == CmdTabClose) {
        CloseTab(tabs, static_cast<size_t>(tab_index));
    } else if (command == CmdTabCloseOthers) {
        CloseTabs(tabs, 0, static_cast<int>(tabs.items.size()) - 1, tab_index);
    } else if (command == CmdTabCloseRight) {
        CloseTabs(tabs, tab_index + 1, static_cast<int>(tabs.items.size()) - 1);
    } else if (!tab.pinned && command >= CmdTabJoinGroupBase &&
               command < CmdTabJoinGroupBase + static_cast<int>(tabs.tab_groups.size())) {
        WillChangeTabStrip();
        tab.tab_group = tabs.tab_groups[static_cast<size_t>(command - CmdTabJoinGroupBase)].id;
        NormalizeGroupRuns(tabs);
    }
    Changed();
}

} // namespace pulse::app

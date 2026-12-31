// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once

#include "app_model.h"
#include "../ui/fluent_menu.h"

#include <functional>

namespace pulse::app {

class TabController {
public:
    struct Callbacks {
        std::function<void(Tab&)> load_tab;
        std::function<void()> invalidate;
        std::function<void()> layout_changed;
        std::function<void()> will_change_layout;
        std::function<std::wstring()> new_tab_path;
        std::function<bool()> close_window_with_last_tab;
        std::function<void()> close_window;
        std::function<void()> will_change_tab_strip;
        std::function<bool(size_t, size_t)> can_stack;
        std::function<void(size_t, size_t)> stack;
    };

    explicit TabController(Callbacks callbacks = {}) : callbacks_(std::move(callbacks)) {}
    void SetCallbacks(Callbacks callbacks) { callbacks_ = std::move(callbacks); }

    void ToggleGroupCollapse(WindowTabs& tabs, int group_id);
    void ShowGroupMenu(WindowTabs& tabs, int group_id, POINT screen_pt, ui::FluentMenu& menu);
    void ShowTabMenu(WindowTabs& tabs, int tab_index, POINT screen_pt, ui::FluentMenu& menu);

    bool CanCloseTab(const WindowTabs& tabs, size_t index) const;
    void CloseTab(WindowTabs& tabs, size_t index) const;

private:
    TabGroup* FindGroup(WindowTabs& tabs, int id) const;
    uint32_t FirstUnusedColor(const WindowTabs& tabs) const;
    void CreateGroupAndEdit(WindowTabs& tabs, int tab_index, POINT screen_pt,
                            ui::FluentMenu& menu);
    void RemoveGroup(WindowTabs& tabs, int group_id) const;
    void PruneEmptyGroups(WindowTabs& tabs) const;
    void CloseTabs(WindowTabs& tabs, int first, int last, int except = -1) const;
    void TogglePin(WindowTabs& tabs, int index);
    void Changed() const;
    void LayoutChanged() const;
    void WillChangeLayout() const;
    void WillChangeTabStrip() const;

    Callbacks callbacks_;
};

} // namespace pulse::app

// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "../app/path_aliases_ui.h"
#include "../model/path_aliases.h"
#include "../common/utf8_file.h"
#include <thread>

namespace pulse::ui {
struct FluentMenuTestPeer {
    inline static FluentMenu* menu = nullptr;
    inline static UINT action = 0;
    inline static bool saw_actions = false;

    static void CALLBACK Drive(HWND, UINT, UINT_PTR, DWORD) {
        if (!menu || !menu->open_ || menu->animating_out_) return;
        if (action == VK_ESCAPE || action == VK_RETURN) {
            SetWindowTextW(menu->edit_, L"Renamed");
            const auto key = action;
            action = 0;
            PostMessageW(menu->hwnd_, WM_KEYDOWN, key, 0);
        } else if (action == WM_RBUTTONUP || action == WM_LBUTTONUP) {
            const int y = FluentMenu::kShadowMargin + static_cast<int>(menu->model_.RowTopPx(1) + 10);
            const UINT click = action;
            action = 0;
            SendMessageW(menu->hwnd_, click, 0, MAKELPARAM(FluentMenu::kShadowMargin + 30, y));
        } else {
            saw_actions = menu->model_.Count() == 2 && menu->model_.At(0)->command == 2 &&
                menu->model_.At(1)->command == 3;
            menu->RequestDismiss();
        }
    }

    static void Run(AppState& s, const std::filesystem::path& root, const std::function<void(bool, const char*)>& check) {
        if (!EnsureMenu(s)) { check(false, "create menu"); return; }
        menu = s.menu.get();
        menu->SetHoverFirstOnOpen(false);
        menu->SetInitialFilterText(L"stale");
        menu->SetAnchorRect({1, 1, 40, 20});
        menu->TrackPopup({80, 80}, {});
        check(menu->hover_first_on_open_ && menu->initial_filter_text_.empty() && !menu->anchor_to_rect_,
            "empty popup cannot leak options into the next menu");
        const auto timer = SetTimer(nullptr, 0, 40, Drive);
        if (!timer) { check(false, "drive menu"); return; }
        s.window_tabs.tab_groups.push_back({7, L"Original"});
        s.window_tabs.Active()->tab_group = 7;
        action = VK_ESCAPE;
        s.tabs.ShowGroupMenu(s.window_tabs, 7, {80, 80}, *menu);
        check(menu->LastFilterQuery() == L"Renamed" && s.window_tabs.tab_groups.front().name == L"Original",
              "Escape discards group rename draft");
        action = VK_RETURN;
        s.tabs.ShowGroupMenu(s.window_tabs, 7, {80, 80}, *menu);
        check(s.window_tabs.tab_groups.front().name == L"Renamed", "Enter commits group name");

        s.places.persist = s.searchHistory.persist = false;
        const auto folder = root / L"profile";
        model::PathAliases aliases;
        const auto config = root / L"default-configuration";
        if (storage::ConfigurationRoot() == config.wstring() &&
            aliases.Set(L"example", folder.wstring()) == model::PathAliasError::None &&
            WriteUtf8FileAtomic((config / L"aliases.json").wstring(), aliases.ToJson())) {
            SetEnvironmentVariableW(L"PULSE_TEST_DATA_DIR", storage::DefaultRoot().c_str());
            InitializePathAliases(s);
            std::wstring resolved;
            for (int i = 0; i < 100 && resolved.empty(); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                ResolvePathAlias(s, L"@example", resolved);
            }
            check(!resolved.empty(), "load isolated alias");
            const auto before = ActiveTab(s)->current_path;
            action = WM_RBUTTONUP;
            ShowPathAliases(s);
            check(saw_actions && ActiveTab(s)->current_path == before, "right click offers edit and remove without navigating");
            action = WM_LBUTTONUP;
            ShowPathAliases(s);
            check(!resolved.empty() && ActiveTab(s)->current_path == fs::NormalizePath(resolved), "left click navigates directly to alias");
        } else check(false, "prepare isolated aliases");
        KillTimer(nullptr, timer);
        menu = nullptr;
    }
};
} // namespace pulse::ui

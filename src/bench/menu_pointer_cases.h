// SPDX-License-Identifier: Apache-2.0
    static void PointerCases(FluentMenu& menu, bool left, void (*check)(bool, const char*)) {
        constexpr int margin = FluentMenu::kShadowMargin;
        if (left) PlaceNearBottomRight(menu);
        else menu.Present(255, 0);
        menu.motion_override_ = 0;
        const auto point = [&](int depth, int row, int percent) {
            const auto& model = depth ? menu.flyouts_[depth - 1]->model : menu.model_;
            return POINT{margin + model.WidthPx() * (left ? 100 - percent : percent) / 100,
                static_cast<LONG>(margin + model.RowTopPx(row) + model.RowHeightPx(row) / 2)};
        };
        const auto edges = [&](int depth) {
            HWND window = depth ? menu.flyouts_[depth - 1]->hwnd : menu.hwnd_;
            const int width = depth ? menu.flyouts_[depth - 1]->model.WidthPx() : menu.model_.WidthPx();
            for (int x : {margin - 1, margin, margin + width - 1, margin + width}) {
                POINT pt{x, point(depth, 0, 50).y};
                const bool outside = x < margin || x >= margin + width;
                if (outside) {
                    SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(pt.x, pt.y));
                    check(menu.result_ == 0 && menu.open_, "shadow release cannot invoke a command");
                }
                ClientToScreen(window, &pt);
                check(SendMessageW(window, WM_NCHITTEST, 0, MAKELPARAM(pt.x, pt.y)) ==
                    (outside ? HTTRANSPARENT : HTCLIENT), "card and shadow share an exact pixel boundary");
            }
        };
        edges(0);
        const int sibling = left ? 0 : 2;
        const auto start = point(0, 1, 15);
        const auto diagonal = point(0, sibling, 65);
        const auto open = [&] {
            menu.OnMouse(start, false);
            ExpireDwell(menu);
            return menu.open_flyouts_ == 1;
        };
        check(open(), "hover opens the parent");
        if (!menu.open_flyouts_) return;
        check((menu.flyouts_[0]->x < menu.base_x_) == left, "actual cascade direction matches fixture");
        edges(1);
        menu.OnMouse(diagonal, false);
        const auto deadline = menu.aim_.deadline;
        check(deadline && menu.hover_row_ == 1 && menu.open_flyouts_ == 1, "diagonal crossing preserves parent");
        menu.OnMouse(point(0, sibling, 75), false);
        check(menu.aim_.deadline == deadline, "continued movement cannot extend protection");
        menu.ExpireHover(deadline - 1);
        check(menu.open_flyouts_ == 1, "hover is protected before timeout");
        menu.ExpireHover(deadline);
        check(!menu.open_flyouts_ && menu.hover_row_ == sibling, "stationary pointer switches on timeout");
        open();
        menu.OnMouse(diagonal, false);
        menu.OnMouse(point(0, sibling, 60), false);
        check(!menu.open_flyouts_, "reversal releases protection inside the triangle");
        open();
        menu.OnMouse(point(0, sibling, 15), false);
        check(!menu.open_flyouts_, "vertical navigation has no delay");
        menu.OnMouse(start, true);
        menu.OnMouse(diagonal, false);
        check(menu.open_flyouts_ && menu.aim_.deadline, "click-open also anchors the triangle");
        SendMessageW(menu.hwnd_, WM_MOUSELEAVE, 0, 0);
        menu.ExpireHover(UINT64_MAX);
        check(menu.open_flyouts_ && !menu.aim_.deadline, "leave cancels deferred hover without closing child");
        menu.HandleMenuKey(VK_ESCAPE);
        check(!menu.open_flyouts_ && menu.open_, "keyboard close overrides pointer protection");
        open();
        menu.OnMouse(diagonal, false);
        if (menu.open_flyouts_) {
            menu.OnSubMouse(point(1, 1, 15), false, 0);
            menu.ExpireHover(UINT64_MAX);
            check(menu.open_flyouts_ == 1 && !menu.aim_.deadline, "entering child cancels parent timeout");
            ExpireDwell(menu);
            menu.OnSubMouse(point(1, sibling, 70), false, 0);
            check(menu.open_flyouts_ == 2 && menu.aim_.deadline, "nested flyout protects its own diagonal");
            menu.ExpireHover(UINT64_MAX);
            check(menu.open_flyouts_ == 1, "nested timeout closes only the deepest level");
        }
        open();
        menu.OnMouse(diagonal, false);
        SendMessageW(menu.hwnd_, WM_LBUTTONDOWN, 0, MAKELPARAM(diagonal.x, diagonal.y));
        SendMessageW(menu.hwnd_, WM_LBUTTONUP, 0, MAKELPARAM(diagonal.x, diagonal.y));
        check(menu.result_ == 100 + sibling, "explicit click bypasses protection");
    }

// SPDX-License-Identifier: Apache-2.0
#include "details_column_menu.h"
#include "details_column_labels.h"
#include "fluent_menu.h"

namespace pulse::ui {

std::optional<model::DetailsColumnPrefs> TrackDetailsColumnMenu(FluentMenu& menu, POINT point,
    const model::DetailsColumnPrefs& columns, bool status_column) {
    using K = model::DetailsColumnKind;
    auto prefs = columns.configured ? columns : model::DefaultDetailsColumns();
    if (!status_column && !prefs.show_cloud_on_local) std::erase(prefs.order, K::Cloud);
    std::vector<FluentMenuItem> items;
    for (size_t index = 2; index < model::kDetailsColumnCount; ++index) {
        const auto kind = static_cast<K>(index);
        FluentMenuItem item;
        item.text = DetailsColumnLabel(kind);
        auto position = std::find(prefs.order.begin(), prefs.order.end(), kind);
        const bool visible = position != prefs.order.end();
        const auto visibility_action = visible ? l10n::Pick(L"隐藏", L"Hide") : l10n::Pick(L"显示", L"Show");
        for (const auto& action : {std::pair{1, visibility_action},
                                   std::pair{2, l10n::Pick(L"向前移动", L"Move earlier")},
                                   std::pair{3, l10n::Pick(L"向后移动", L"Move later")}}) {
            FluentMenuItem child;
            child.text = action.second; child.command = static_cast<int>(index) * 10 + action.first;
            child.enabled = action.first == 1 || (visible && (action.first == 2
                ? position != prefs.order.begin() + 1 : position + 1 != prefs.order.end()));
            item.children.push_back(std::move(child));
        }
        items.push_back(std::move(item));
    }
    items.back().separator_after = true;
    FluentMenuItem reset; reset.command = 1;
    reset.text = l10n::Pick(L"恢复默认列", L"Reset columns"); items.push_back(std::move(reset));
    const int action = menu.TrackPopup(point, std::move(items));
    if (!action) return std::nullopt;
    if (action == 1) prefs = {};
    else {
        const auto kind = static_cast<K>(action / 10);
        auto position = std::find(prefs.order.begin(), prefs.order.end(), kind);
        if (action % 10 == 1) {
            const bool show = position == prefs.order.end();
            if (kind == K::Cloud) prefs.show_cloud_on_local = show && !status_column;
            if (show) prefs.order.push_back(kind);
            else prefs.order.erase(position);
        } else if (action % 10 == 2 && position != prefs.order.end() && position != prefs.order.begin() + 1)
            std::iter_swap(position, position - 1);
        else if (action % 10 == 3 && position != prefs.order.end() && position + 1 != prefs.order.end())
            std::iter_swap(position, position + 1);
    }
    return prefs;
}

} // namespace pulse::ui

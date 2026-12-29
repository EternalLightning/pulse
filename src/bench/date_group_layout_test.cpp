// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "../ui/date_groups.h"
#include "../ui/view_layout.h"
#include <d2d1helper.h>
#include <cstdio>
#include <memory>
#include <tuple>

namespace {

FILETIME LocalDate(WORD year, WORD month, WORD day) {
    SYSTEMTIME date{};
    date.wYear = year;
    date.wMonth = month;
    date.wDay = day;
    date.wHour = 12;
    FILETIME local{}, utc{};
    SystemTimeToFileTime(&date, &local);
    LocalFileTimeToFileTime(&local, &utc);
    return utc;
}

} // namespace

int main() {
    using namespace pulse;
    for (float scale : {1.0f, 1.5f, 2.0f, 2.5f, 3.0f}) {
        for (float width : {100.0f, 800.0f}) {
            const auto bounds = D2D1::RectF(0, 0, width * scale, 600 * scale);
            const ui::ViewLayout large(ui::ViewMode::LargeIcons, bounds, 2, 0, 0, scale);
            const ui::ViewLayout extra(ui::ViewMode::ExtraLargeIcons, bounds, 2, 0, 0, scale);
            const auto normal = large.IconRect(0);
            const auto icon = extra.IconRect(0);
            const float delta = (icon.right - icon.left) - (normal.right - normal.left);
            if (delta < 0 || (width > 100 && delta == 0) || icon.left < 0 ||
                icon.right > bounds.right || icon.bottom > extra.NameRect(0).top) {
                std::printf("[FAIL] Extra large icon bounds at %.0f%% and %.0f DIP\n", scale * 100, width);
                return 1;
            }
        }
    }
    std::printf("[PASS] Extra large icons retain their size ordering and fit narrow panes\n");
    bool gutters = true;
    for (const float scale : {1.0f, 1.5f, 2.0f}) {
        const auto bounds = D2D1::RectF(0, 0, 500 * scale, 205 * scale);
        ui::ViewLayout grid(ui::ViewMode::ExtraLargeIcons, bounds, 20, 0, 0, scale);
        const float gutter_x = grid.Metrics().columns * grid.Metrics().cell_width + 1;
        gutters &= grid.HitTest(gutter_x, 5) == -1 && grid.HitTest(5, 5) == 0;
        ui::ViewLayout list(ui::ViewMode::List, bounds, 20, 0, 0, scale);
        const float gutter_y = list.Metrics().rows_per_column * list.Metrics().cell_height + 1;
        gutters &= list.HitTest(5 * scale, gutter_y) == -1 && list.HitTest(5 * scale, 5 * scale) == 0;
    }
    std::printf("[%s] unused grid columns and list rows do not select another item\n",
        gutters ? "PASS" : "FAIL");
    bool marquee_gutters = true;
    for (const auto mode : {ui::ViewMode::SmallIcons, ui::ViewMode::List, ui::ViewMode::Tiles}) {
        for (const float scale : {1.0f, 1.5f, 2.0f}) {
            const auto bounds = D2D1::RectF(20 * scale, 30 * scale, 600 * scale, 234 * scale);
            const ui::ViewLayout filled(mode, bounds, 100, 0, 0, scale);
            const auto cell = filled.ItemRect(0);
            const auto icon = filled.IconRect(0);
            const auto name = filled.NameRect(0);
            bool hit = filled.HitTest(cell.left + scale, (cell.top + cell.bottom) * 0.5f) == -1 &&
                filled.HitTest(cell.right - scale, (cell.top + cell.bottom) * 0.5f) == -1 &&
                filled.HitTest((cell.left + cell.right) * 0.5f, cell.top + scale) == -1 &&
                filled.HitTest((cell.left + cell.right) * 0.5f, cell.bottom - scale) == -1 &&
                filled.HitTest((icon.left + icon.right) * 0.5f, (icon.top + icon.bottom) * 0.5f) == 0 &&
                filled.HitTest(name.left + scale, (name.top + name.bottom) * 0.5f) == 0;
            const bool horizontal = mode == ui::ViewMode::List;
            const ui::ViewLayout scrolled(mode, bounds, 100,
                horizontal ? filled.Metrics().cell_width : 0,
                horizontal ? 0 : filled.Metrics().cell_height, scale);
            const int next = horizontal ? filled.Metrics().rows_per_column : filled.Metrics().columns;
            const auto next_cell = scrolled.ItemRect(next);
            const auto next_icon = scrolled.IconRect(next);
            hit &= scrolled.HitTest(next_cell.left + scale, (next_cell.top + next_cell.bottom) * 0.5f) == -1 &&
                scrolled.HitTest((next_icon.left + next_icon.right) * 0.5f,
                    (next_icon.top + next_icon.bottom) * 0.5f) == next;
            const auto narrow_bounds = D2D1::RectF(0, 0, 3 * scale, 3 * scale);
            const ui::ViewLayout narrow(mode, narrow_bounds, 100, 0, 0, scale);
            hit &= narrow.HitTest(0.25f * scale, 1.5f * scale) == -1 &&
                narrow.HitTest(1.5f * scale, 1.5f * scale) == 0 &&
                narrow.HitTest(3 * scale, 1.5f * scale) == -1;
            if (!hit) std::printf("[FAIL] marquee gutter mode=%d scale=%.1f\n", static_cast<int>(mode), scale);
            marquee_gutters &= hit;
        }
    }
    std::printf("[%s] filled small-icon, list and tile cells preserve marquee gutters and content hits across DPI and scrolling\n",
        marquee_gutters ? "PASS" : "FAIL");
    auto entries = std::make_shared<std::vector<fs::DirEntry>>();
    for (const auto& date : {std::tuple{2026, 9, 29}, {2026, 9, 28},
                             {2026, 9, 23}, {2026, 9, 22},
                             {2026, 9, 14}, {2026, 8, 31}}) {
        fs::DirEntry entry;
        entry.mtime = LocalDate(static_cast<WORD>(std::get<0>(date)),
            static_cast<WORD>(std::get<1>(date)), static_cast<WORD>(std::get<2>(date)));
        entries->push_back(entry);
    }
    SYSTEMTIME today{};
    today.wYear = 2026;
    today.wMonth = 9;
    today.wDay = 29;
    const auto groups = ui::BuildGroupedView(entries, nullptr, ui::GroupMode::DateModified,
        model::SortDirection::Desc, today).groups;
    const bool buckets = groups.size() == 5 && groups[0].bucket == 0 &&
        groups[1].bucket == 1 && groups[2].bucket == 3 &&
        groups[2].count == 2 && groups[3].bucket == 4 && groups[4].bucket == 5;
    ui::ViewLayout layout(ui::ViewMode::Details, D2D1::RectF(0, 0, 600, 200),
        entries->size(), 0, 0, 1.0f, 34.0f, &groups);
    const auto first = layout.ItemRect(0);
    const auto second = layout.ItemRect(1);
    const bool geometry = first.top == ui::kDateGroupHeaderDip &&
        second.top == first.bottom + ui::kDateGroupHeaderDip &&
        layout.IconRect(0).left - first.left == 18.0f &&
        layout.NameRect(0).left - layout.IconRect(0).right == 12.0f &&
        layout.HitTest(80, 10) == -1 &&
        layout.HitTest(80, first.top + 5) == 0 &&
        layout.HitTest(80, second.top + 5) == 1 &&
        layout.ContentHeight() == 6 * 34 + 5 * ui::kDateGroupHeaderDip;
    ui::ViewLayout scrolled(ui::ViewMode::Details, D2D1::RectF(0, 0, 600, 200),
        entries->size(), 0, 75, 1.0f, 34.0f, &groups);
    const auto [visible_first, visible_last] = scrolled.VisibleRange();
    const std::vector<int> filtered{0, 2, 5};
    const auto filtered_groups = ui::BuildGroupedView(entries, &filtered, ui::GroupMode::DateModified,
        model::SortDirection::Desc, today).groups;
    const bool scrolled_and_filtered = scrolled.HitTest(80, 10) == -1 &&
        scrolled.HitTest(80, 35) == 1 && visible_first <= 1 && visible_last >= 1 &&
        filtered_groups.size() == 3 && filtered_groups[0].first == 0 &&
        filtered_groups[1].first == 1 && filtered_groups[2].first == 2;
    const std::vector<ui::DateGroup> stripe_groups{{0, 3, 0}, {3, 3, 1}};
    ui::ViewLayout stripes(ui::ViewMode::Details, D2D1::RectF(0, 0, 600, 500),
        6, 0, 0, 1, 34, &stripe_groups);
    const std::vector<ui::DateGroup> reduced_groups{{0, 2, 0}, {2, 3, 1}};
    ui::ViewLayout reduced(ui::ViewMode::Details, D2D1::RectF(0, 0, 600, 500),
        5, 0, 75, 1, 34, &reduced_groups);
    const bool stripe_parity = !stripes.IsStripedRow(0) && stripes.IsStripedRow(1) &&
        !stripes.IsStripedRow(2) && !stripes.IsStripedRow(3) && stripes.IsStripedRow(4) &&
        !stripes.IsStripedRow(5) && !reduced.IsStripedRow(2) && reduced.IsStripedRow(3) &&
        !reduced.IsStripedRow(4) && !reduced.IsStripedRow(-1) && !reduced.IsStripedRow(5);
    std::printf("[%s] zebra parity restarts within each group and survives odd-size edits and scrolling\n",
        stripe_parity ? "PASS" : "FAIL");
    const bool ok = buckets && geometry && scrolled_and_filtered && stripe_parity;
    std::printf("[%s] date buckets and grouped row hit testing\n", ok ? "PASS" : "FAIL");
    return ok && gutters && marquee_gutters ? 0 : 1;
}

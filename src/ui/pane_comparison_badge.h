// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "../common/localization.h"
#include "../common/path_utils.h"
#include "../fs/pane_comparison.h"
#include "ui_renderer.h"

namespace pulse::ui {

struct ComparisonMark {
    D2D1_RECT_F bounds{};
    fs::PaneDifference value{};
    int source = -1;
    int side = -1; // A merged mark spans the two tracks.
};

inline std::wstring_view ComparisonLabel(fs::PaneDifference value, bool compact) {
    using D = fs::PaneDifference;
    using S = l10n::StringId;
    S label = S::PaneUnchecked;
    std::wstring_view symbol = L"?";
    switch (value) {
    case D::LeftOnly: label = S::PaneOnlyLeft; symbol = L"←"; break;
    case D::RightOnly: label = S::PaneOnlyRight; symbol = L"→"; break;
    case D::Newer: label = S::PaneNewer; symbol = L"↑"; break;
    case D::Older: label = S::PaneOlder; symbol = L"↓"; break;
    case D::Size: label = S::PaneSizeDiff; symbol = L"≠"; break;
    case D::Type: label = S::PaneTypeDiff; symbol = L"≠"; break;
    case D::Content: label = S::PaneDataDiff; symbol = L"≠"; break;
    case D::Unverified: break;
    case D::Ambiguous: label = S::PaneNameClash; break;
    case D::BothFolders: label = S::PaneBothFolders; symbol = L"↔"; break;
    case D::Match: label = S::PaneMatch; symbol = L"≈"; break;
    case D::Equal: label = S::PaneEqual; symbol = L"="; break;
    }
    return compact ? symbol : std::wstring_view(l10n::Get(label));
}

inline D2D1_RECT_F ComparisonCard(const WindowViewModel& vm, float scale) {
    if (vm.pane_slots.size() != 2 || !vm.pane_slots[0].pane.comparison ||
        !vm.pane_slots[1].pane.comparison) return {};
    const auto& a = vm.pane_slots[0].rect;
    const auto& b = vm.pane_slots[1].rect;
    if (b.left - a.right < 40 * scale) return {};
    return D2D1::RectF(a.right + 4 * scale, a.top, b.left - 4 * scale, a.bottom);
}

inline std::vector<ComparisonMark> ComparisonMarks(const MainRenderer& renderer, const WindowViewModel& vm,
                                                  D2D1_RECT_F card, float scale) {
    std::vector<ComparisonMark> marks;
    if (card.right <= card.left) return marks;
    const float mid = (card.left + card.right) * 0.5f;
    const float half_height = 10 * scale;
    size_t left_count = 0;
    for (int side = 0; side < 2; ++side) {
        const auto& slot = vm.pane_slots[side];
        const auto& pane = slot.pane;
        if (!pane.snapshot || pane.loading || pane.projection_loading) continue;
        const auto rows = renderer.PaneListRect(pane, slot.rect);
        const auto layout = renderer.MakePaneLayout(pane, slot.rect);
        const auto [first, last] = layout.VisibleRange();
        const float begin = side ? mid + scale : card.left + scale;
        const float end = side ? card.right - scale : mid - scale;
        const size_t start = marks.size();
        for (int row = first; row >= 0 && row <= last; ++row) {
            const int source = pane.SourceIndex(row);
            if (source < 0 || static_cast<size_t>(source) >= pane.comparison->rows.size()) continue;
            const auto cell = renderer.EmbeddedFileItemRect(pane, layout, rows, row);
            const float y = (cell.top + cell.bottom) * 0.5f;
            if (cell.right <= rows.left || cell.left >= rows.right ||
                y - half_height < rows.top || y + half_height > rows.bottom ||
                (pane.file_group_positions && y + half_height > layout.ClippedItemRect(row).bottom)) continue;
            marks.push_back({D2D1::RectF(cell.left, y - half_height, end, y + half_height),
                pane.comparison->rows[source], source, side});
        }
        // Multiple items on one grid/list line keep their left-to-right order.
        std::sort(marks.begin() + static_cast<ptrdiff_t>(start), marks.end(), [](const auto& a, const auto& b) {
            return a.bounds.top == b.bounds.top ? a.bounds.left < b.bounds.left : a.bounds.top < b.bounds.top;
        });
        size_t out = start;
        for (size_t i = start; i < marks.size();) {
            size_t next = i + 1;
            while (next < marks.size() && marks[next].bounds.top == marks[i].bounds.top) ++next;
            const float width = (end - begin) / static_cast<float>(next - i);
            if (out == start || marks[i].bounds.top >= marks[out - 1].bounds.bottom) {
                for (size_t k = i; k < next; ++k) {
                    auto mark = marks[k];
                    mark.bounds.left = begin + static_cast<float>(k - i) * width;
                    mark.bounds.right = mark.bounds.left + width;
                    marks[out++] = mark;
                }
            }
            i = next;
        }
        marks.resize(out);
        if (!side) left_count = out;
    }
    // Only merge aligned, uniquely paired files. A shared row number or
    // matching status is insufficient after independent filtering or scroll.
    size_t left = 0;
    size_t out = left_count;
    for (size_t right = left_count; right < marks.size(); ++right) {
        auto& b = marks[right];
        while (left < left_count && marks[left].bounds.top < b.bounds.top - 0.5f) ++left;
        if (left < left_count) {
            auto& a = marks[left];
            if (std::abs(a.bounds.top - b.bounds.top) <= 0.5f && a.value == b.value &&
                a.value != fs::PaneDifference::Ambiguous &&
                a.bounds.left == card.left + scale && std::abs(a.bounds.right - (mid - scale)) < 0.5f &&
                b.bounds.left == mid + scale && std::abs(b.bounds.right - (card.right - scale)) < 0.5f &&
                path::EqualInsensitive((*vm.pane_slots[0].pane.snapshot)[a.source].name,
                                       (*vm.pane_slots[1].pane.snapshot)[b.source].name)) {
                a.bounds.right = b.bounds.right;
                a.side = -1;
                ++left;
                continue;
            }
        }
        marks[out++] = b;
    }
    marks.resize(out);
    return marks;
}

} // namespace pulse::ui

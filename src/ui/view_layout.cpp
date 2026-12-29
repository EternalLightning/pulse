// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "view_layout.h"
#include "photo_layout.h"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace pulse::ui {

std::optional<ViewMode> ViewModeForWheel(ViewMode mode, int delta, int& remainder) noexcept {
    const int accumulated = remainder + delta;
    const int steps = accumulated / WHEEL_DELTA;
    remainder = accumulated % WHEEL_DELTA;
    if (!steps) return std::nullopt;
    if (IsPhotoView(mode))
        return ViewModeFromIndex(std::clamp(ViewModeIndex(mode) + steps,
            ViewModeIndex(ViewMode::PhotosSmall), ViewModeIndex(ViewMode::PhotosExtraLarge)));
    return ViewModeFromIndex(std::clamp(ViewModeIndex(mode) - steps, 0, ViewModeIndex(ViewMode::Content)));
}

bool ShowsColumnHeader(ViewMode mode) noexcept { return mode == ViewMode::Details; }

bool ShowsFolderSize(ViewMode mode) noexcept {
    return mode == ViewMode::Tiles || mode == ViewMode::Content ||
        mode == ViewMode::MediumIcons || mode == ViewMode::LargeIcons ||
        mode == ViewMode::ExtraLargeIcons;
}

bool UsesThumbnails(ViewMode mode) noexcept {
    return mode == ViewMode::ExtraLargeIcons || mode == ViewMode::LargeIcons ||
           mode == ViewMode::MediumIcons || mode == ViewMode::Tiles ||
           mode == ViewMode::Content || IsPhotoView(mode);
}

D2D1_RECT_F DetailsContentRect(D2D1_RECT_F bounds, float scale) noexcept {
    const float unit = std::max(0.5f, scale);
    const float width = std::max(0.0f, bounds.right - bounds.left);
    bounds.left += std::min(8.0f * unit, width * 0.25f);
    bounds.right = std::max(bounds.left, bounds.right - std::min(22.0f * unit, width * 0.5f));
    return bounds;
}

ViewLayout::ViewLayout(ViewMode mode, D2D1_RECT_F viewport, size_t item_count,
                       float scroll_x, float scroll_y, float scale,
                       float row_height_dip, const std::vector<DateGroup>* date_groups,
                       const FileGroupPositions* positions, bool paint_groups,
                       std::shared_ptr<const PhotoLayout> photos)
    : mode_(mode), viewport_(viewport), count_(item_count),
      scroll_x_(std::max(0.0f, scroll_x)), scroll_y_(std::max(0.0f, scroll_y)),
      scale_(std::max(0.5f, scale)),
      date_groups_(mode == ViewMode::Details && date_groups && !date_groups->empty()
          ? date_groups : nullptr),
      positions_(date_groups_ ? positions : nullptr), paint_groups_(paint_groups) {
    if (mode_ == ViewMode::Details) viewport_ = DetailsContentRect(viewport_, scale_);
    const float width = std::max(1.0f, viewport_.right - viewport_.left);
    const float height = std::max(1.0f, viewport_.bottom - viewport_.top);
    auto grid = [&](float cell_w, float cell_h, float icon, bool fixed_pixel_tier = false) {
        const float factor = fixed_pixel_tier ? 1.0f : scale_;
        metrics_.cell_width = std::min(width, cell_w * factor);
        metrics_.cell_height = cell_h * factor;
        metrics_.icon_size = icon * factor;
        metrics_.columns = std::max(1, static_cast<int>(width / metrics_.cell_width));
        if (!fixed_pixel_tier)
            metrics_.cell_width = width / static_cast<float>(metrics_.columns);
        const size_t rows = (count_ + static_cast<size_t>(metrics_.columns) - 1) /
                            static_cast<size_t>(metrics_.columns);
        content_width_ = width;
        content_height_ = static_cast<float>(rows) * metrics_.cell_height;
    };
    switch (mode_) {
    case ViewMode::PhotosSmall:
    case ViewMode::PhotosMedium:
    case ViewMode::Photos:
    case ViewMode::PhotosExtraLarge:
        photos_ = photos ? std::move(photos) :
            std::make_shared<PhotoLayout>(static_cast<int>(count_), width, scale_, mode_);
        metrics_.icon_size = PhotoHeight(mode_) * scale_;
        metrics_.cell_height = metrics_.icon_size + 34.0f * scale_;
        metrics_.cell_width = std::min(width, metrics_.icon_size * 1.25f + 12.0f * scale_);
        metrics_.columns = std::max(1, static_cast<int>(width / metrics_.cell_width));
        content_width_ = width;
        content_height_ = photos_->Height();
        scroll_y_ = std::min(scroll_y_, MaxScrollY());
        break;
    case ViewMode::ExtraLargeIcons: {
        // Preserve the 240 px thumbnail tier while keeping it larger than 96 DIP at high DPI.
        const float side = std::max(240.0f, 120.0f * scale_);
        grid(std::max(280.0f, side + 20.0f * scale_), side + 64.0f * scale_, side, true);
        break;
    }
    case ViewMode::LargeIcons: grid(116.0f, 160.0f, 96.0f); break;
    case ViewMode::MediumIcons: grid(112.0f, 112.0f, 48.0f); break;
    case ViewMode::SmallIcons: grid(144.0f, 28.0f, 16.0f); break;
    case ViewMode::Tiles: grid(280.0f, 72.0f, 48.0f); break;
    case ViewMode::List: {
        metrics_.cell_width = 220.0f * scale_;
        metrics_.cell_height = 24.0f * scale_;
        metrics_.icon_size = 16.0f * scale_;
        metrics_.column_major = true;
        metrics_.rows_per_column = std::max(1, static_cast<int>(height / metrics_.cell_height));
        const size_t cols = (count_ + static_cast<size_t>(metrics_.rows_per_column) - 1) /
                            static_cast<size_t>(metrics_.rows_per_column);
        metrics_.columns = static_cast<int>(std::max<size_t>(1, cols));
        content_width_ = static_cast<float>(cols) * metrics_.cell_width;
        content_height_ = height;
        break;
    }
    case ViewMode::Details:
        metrics_.cell_width = width;
        metrics_.cell_height = (row_height_dip > 0.0f ? row_height_dip : 28.0f) * scale_;
        metrics_.icon_size = 16.0f * scale_;
        content_width_ = width;
        content_height_ = (positions_ ? positions_->painted_rows : static_cast<float>(count_)) * metrics_.cell_height +
            (date_groups_ ? date_groups_->size() * kDateGroupHeaderDip * scale_ : 0.0f);
        break;
    case ViewMode::Content:
        metrics_.cell_width = width;
        metrics_.cell_height = 76.0f * scale_;
        metrics_.icon_size = 32.0f * scale_;
        content_width_ = width;
        content_height_ = static_cast<float>(count_) * metrics_.cell_height;
        break;
    }
}

float ViewLayout::MaxScrollX() const noexcept {
    return std::max(0.0f, content_width_ - (viewport_.right - viewport_.left));
}

float ViewLayout::MaxScrollY() const noexcept {
    return std::max(0.0f, content_height_ - (viewport_.bottom - viewport_.top));
}

static size_t GroupForSourceRow(const std::vector<DateGroup>& source, int row) noexcept {
    const auto end = std::upper_bound(source.begin(), source.end(), row,
        [](int value, const DateGroup& group) { return value < group.first; });
    return static_cast<size_t>(end - source.begin() - 1);
}

int FileGroupPositions::ToGroupedRow(const std::vector<DateGroup>& source, int row) const noexcept {
    if (row < 0 || row >= visible_rows) return -1;
    const auto group = std::upper_bound(groups.begin(), groups.end(), row,
        [](int value, const Group& entry) { return value < entry.visible_end; });
    const auto& range = source[static_cast<size_t>(group - groups.begin())];
    return range.first + range.count - (group->visible_end - row);
}

int FileGroupPositions::ToVisibleRow(const std::vector<DateGroup>& source, int row) const noexcept {
    if (row < 0) return -1;
    const size_t index = GroupForSourceRow(source, row);
    const auto& range = source[index];
    return groups[index].collapsed ? -1 : groups[index].visible_end - range.count + row - range.first;
}

size_t ViewLayout::GroupForRow(int grouped_row) const noexcept {
    return GroupForSourceRow(*date_groups_, grouped_row);
}

D2D1_RECT_F ViewLayout::ItemRect(int index) const noexcept {
    if (index < 0 || static_cast<size_t>(index) >= count_) return {};
    if (photos_) {
        const auto cell = photos_->Cell(index);
        const float top = viewport_.top - scroll_y_;
        return {viewport_.left + cell.left, top + cell.top, viewport_.left + cell.right, top + cell.bottom};
    }
    if (positions_) {
        const int grouped = paint_groups_ ? index : positions_->ToGroupedRow(*date_groups_, index);
        const size_t group = GroupForRow(grouped);
        const auto header = GroupHeaderRect(group);
        const float top = header.bottom + (grouped - (*date_groups_)[group].first) * metrics_.cell_height;
        return {header.left, top, header.right, top + metrics_.cell_height};
    }
    int row = 0;
    int col = 0;
    if (metrics_.column_major) {
        col = index / metrics_.rows_per_column;
        row = index % metrics_.rows_per_column;
    } else {
        col = index % metrics_.columns;
        row = index / metrics_.columns;
    }
    const float left = viewport_.left + col * metrics_.cell_width - scroll_x_;
    float top = viewport_.top + row * metrics_.cell_height - scroll_y_;
    if (date_groups_) {
        const auto end = std::upper_bound(date_groups_->begin(), date_groups_->end(), index,
            [](int value, const DateGroup& group) { return value < group.first; });
        top += static_cast<float>(end - date_groups_->begin()) * kDateGroupHeaderDip * scale_;
    }
    return D2D1_RECT_F{left, top, left + metrics_.cell_width, top + metrics_.cell_height};
}

D2D1_RECT_F ViewLayout::GroupHeaderRect(size_t group_index) const noexcept {
    if (!date_groups_ || group_index >= date_groups_->size()) return {};
    const float header_height = kDateGroupHeaderDip * scale_;
    const float left = viewport_.left - scroll_x_;
    const float preceding_rows = positions_ ? positions_->groups[group_index].preceding_rows :
        count_ ? static_cast<float>((*date_groups_)[group_index].first) : 0.0f;
    const float top = viewport_.top - scroll_y_ + static_cast<float>(group_index) * header_height +
        preceding_rows * metrics_.cell_height;
    return {left, top, left + metrics_.cell_width, top + header_height};
}

float ViewLayout::GroupExpansion(size_t group_index) const noexcept {
    return positions_ ? positions_->groups[group_index].expansion : count_ ? 1.0f : 0.0f;
}

D2D1_RECT_F ViewLayout::GroupContentRect(size_t group_index) const noexcept {
    auto rect = GroupHeaderRect(group_index);
    rect.top = rect.bottom;
    rect.bottom += (*date_groups_)[group_index].count * metrics_.cell_height * GroupExpansion(group_index);
    return rect;
}

size_t ViewLayout::GroupAtY(float y) const noexcept {
    size_t lo = 0, hi = date_groups_->size();
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (GroupHeaderRect(mid).top <= y) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

std::pair<size_t, size_t> ViewLayout::VisibleGroups() const noexcept {
    if (!date_groups_) return {};
    const size_t upper = GroupAtY(viewport_.top);
    return {upper ? upper - 1 : 0, GroupAtY(viewport_.bottom)};
}

std::pair<int, int> ViewLayout::VisibleGroupRows(size_t group_index) const noexcept {
    const auto clip = GroupContentRect(group_index);
    const auto& group = (*date_groups_)[group_index];
    const float top = std::max(clip.top, viewport_.top);
    const float bottom = std::min(clip.bottom, viewport_.bottom);
    if (bottom <= top) return {};
    const int first = static_cast<int>((top - clip.top) / metrics_.cell_height);
    const int end = std::min(group.count, static_cast<int>(std::ceil((bottom - clip.top) / metrics_.cell_height)));
    return {group.first + first, group.first + end};
}

int ViewLayout::GroupHeaderHit(float x, float y) const noexcept {
    if (!date_groups_ || x < viewport_.left || x >= viewport_.right || y < viewport_.top || y >= viewport_.bottom)
        return -1;
    const size_t after = GroupAtY(y);
    return after && y < GroupHeaderRect(after - 1).bottom ? static_cast<int>(after - 1) : -1;
}

D2D1_RECT_F ViewLayout::ClippedItemRect(int row) const noexcept {
    auto rect = ItemRect(row);
    if (positions_) {
        const int grouped = paint_groups_ ? row : positions_->ToGroupedRow(*date_groups_, row);
        if (grouped < 0 || static_cast<size_t>(row) >= count_) return {};
        rect.bottom = std::min(rect.bottom, GroupContentRect(GroupForRow(grouped)).bottom);
        rect.top = std::min(rect.top, rect.bottom);
    }
    return rect;
}

bool ViewLayout::IsStripedRow(int index) const noexcept {
    if (index < 0 || static_cast<size_t>(index) >= count_) return false;
    int local = index;
    if (positions_) {
        const int grouped = paint_groups_ ? index : positions_->ToGroupedRow(*date_groups_, index);
        local = grouped - (*date_groups_)[GroupForRow(grouped)].first;
    } else if (date_groups_) {
        const auto end = std::upper_bound(date_groups_->begin(), date_groups_->end(), index,
            [](int value, const DateGroup& group) { return value < group.first; });
        if (end != date_groups_->begin()) local -= std::prev(end)->first;
    }
    return (local & 1) != 0;
}

D2D1_RECT_F ViewLayout::IconRect(int index) const noexcept {
    const D2D1_RECT_F cell = ItemRect(index);
    if (photos_) {
        const float inset = std::min(6.0f * scale_, (cell.right - cell.left) * 0.1f);
        return {cell.left + inset, cell.top + 4 * scale_, cell.right - inset, cell.bottom - 30 * scale_};
    }
    const float icon = metrics_.icon_size;
    const float pad = (mode_ == ViewMode::Details ? 18.0f : 8.0f) * scale_;
    if (mode_ == ViewMode::ExtraLargeIcons || mode_ == ViewMode::LargeIcons ||
        mode_ == ViewMode::MediumIcons) {
        const float available = std::max(16.0f, cell.right - cell.left - pad * 2.0f);
        const float fittedIcon = std::min(icon, available);
        const float left = cell.left + (cell.right - cell.left - fittedIcon) * 0.5f;
        return {left, cell.top + pad, left + fittedIcon, cell.top + pad + fittedIcon};
    }
    const float top = cell.top + (cell.bottom - cell.top - icon) * 0.5f;
    return {cell.left + pad, top, cell.left + pad + icon, top + icon};
}

D2D1_RECT_F ViewLayout::NameRect(int index) const noexcept {
    D2D1_RECT_F cell = ItemRect(index);
    if (photos_) {
        const auto icon = IconRect(index);
        return {icon.left, icon.bottom + 2 * scale_, icon.right, cell.bottom - 4 * scale_};
    }
    const float pad = (mode_ == ViewMode::Details ? 18.0f : 8.0f) * scale_;
    const float icon = metrics_.icon_size;
    if (mode_ == ViewMode::ExtraLargeIcons || mode_ == ViewMode::LargeIcons ||
        mode_ == ViewMode::MediumIcons) {
        const D2D1_RECT_F icon_rect = IconRect(index);
        const float top = std::min(cell.bottom - 4.0f * scale_,
                                   icon_rect.bottom + 4.0f * scale_);
        return {cell.left + pad, top, cell.right - pad, top + 24.0f * scale_};
    }
    if (mode_ == ViewMode::Tiles || mode_ == ViewMode::Content) {
        const float left = cell.left + pad + icon + 10.0f * scale_;
        return {left, cell.top + 7.0f * scale_, cell.right - pad,
                cell.top + 31.0f * scale_};
    }
    const float left = cell.left + pad + icon +
        (mode_ == ViewMode::Details ? 12.0f : 8.0f) * scale_;
    return {left, cell.top + 1.0f * scale_, cell.right - pad,
            cell.bottom - 1.0f * scale_};
}

D2D1_RECT_F ViewLayout::FolderSizeRect(int index) const noexcept {
    if (!ShowsFolderSize(mode_)) return {};
    const auto name = NameRect(index);
    const float top = name.top + 25.0f * scale_;
    return {name.left, top, name.right, top + 22.0f * scale_};
}

int ViewLayout::HitTest(float x, float y) const noexcept {
    if (x < viewport_.left || x >= viewport_.right || y < viewport_.top || y >= viewport_.bottom)
        return -1;
    const float local_x = x - viewport_.left + scroll_x_;
    const float local_y = y - viewport_.top + scroll_y_;
    if (photos_) {
        const int i = photos_->At(local_x, local_y);
        if (i < 0) return -1;
        const auto cell = ItemRect(i);
        const float gutter = std::min(3 * scale_, (cell.right - cell.left) * 0.15f);
        return x >= cell.left + gutter && x < cell.right - gutter &&
            y >= cell.top + scale_ && y < cell.bottom - scale_ ? i : -1;
    }
    const int col = std::max(0, static_cast<int>(local_x / metrics_.cell_width));
    if (date_groups_) {
        int lo = 0, hi = static_cast<int>(count_);
        while (lo < hi) {
            const int mid = lo + (hi - lo) / 2;
            if (ClippedItemRect(mid).bottom <= y) lo = mid + 1;
            else hi = mid;
        }
        if (lo >= static_cast<int>(count_)) return -1;
        const auto cell = ClippedItemRect(lo);
        return y >= cell.top && y < cell.bottom ? lo : -1;
    }
    const int row = std::max(0, static_cast<int>(local_y / metrics_.cell_height));
    if (col >= metrics_.columns ||
        (metrics_.column_major && row >= metrics_.rows_per_column)) return -1;
    const int index = metrics_.column_major
        ? col * metrics_.rows_per_column + row
        : row * metrics_.columns + col;
    if (index < 0 || static_cast<size_t>(index) >= count_) return -1;
    if (mode_ == ViewMode::MediumIcons || mode_ == ViewMode::LargeIcons ||
        mode_ == ViewMode::SmallIcons || mode_ == ViewMode::List || mode_ == ViewMode::Tiles) {
        const auto cell = ItemRect(index);
        const float gutter_x = std::min({4.0f * scale_, metrics_.cell_width * 0.25f,
            (viewport_.right - viewport_.left) * 0.25f});
        const float gutter_y = std::min({4.0f * scale_, metrics_.cell_height * 0.25f,
            (viewport_.bottom - viewport_.top) * 0.25f});
        if (x < cell.left + gutter_x || x >= cell.right - gutter_x ||
            y < cell.top + gutter_y || y >= cell.bottom - gutter_y) return -1;
    }
    return index;
}

std::pair<int, int> ViewLayout::VisibleRange() const noexcept {
    if (count_ == 0) return {-1, -1};
    if (photos_) {
        const float pad = metrics_.cell_height;
        return {photos_->First(scroll_y_ - pad),
            photos_->End(scroll_y_ + viewport_.bottom - viewport_.top + pad) - 1};
    }
    if (date_groups_) {
        auto first_at = [&](float y) {
            int lo = 0, hi = static_cast<int>(count_);
            while (lo < hi) {
                const int mid = lo + (hi - lo) / 2;
                if (ClippedItemRect(mid).bottom < y) lo = mid + 1;
                else hi = mid;
            }
            return lo;
        };
        const int first = std::max(0, first_at(viewport_.top) - 1);
        const int last = std::min(static_cast<int>(count_) - 1,
            first_at(viewport_.bottom + metrics_.cell_height));
        return {first, last};
    }
    int first = 0;
    int last = static_cast<int>(count_) - 1;
    if (metrics_.column_major) {
        const int first_col = std::max(0, static_cast<int>(scroll_x_ / metrics_.cell_width) - 1);
        const int last_col = std::min(metrics_.columns - 1,
            static_cast<int>((scroll_x_ + viewport_.right - viewport_.left) / metrics_.cell_width) + 1);
        first = first_col * metrics_.rows_per_column;
        last = std::min(last, (last_col + 1) * metrics_.rows_per_column - 1);
    } else {
        const int first_row = std::max(0, static_cast<int>(scroll_y_ / metrics_.cell_height) - 1);
        const int last_row = static_cast<int>((scroll_y_ + viewport_.bottom - viewport_.top) /
                                               metrics_.cell_height) + 1;
        first = first_row * metrics_.columns;
        last = std::min(last, (last_row + 1) * metrics_.columns - 1);
    }
    return {first, last};
}

int ViewLayout::IndexForKey(int current, WPARAM key) const noexcept {
    if (!count_) return -1;
    const int last = static_cast<int>(count_) - 1;
    const int horizontal = metrics_.column_major ? metrics_.rows_per_column : 1;
    const int vertical = metrics_.column_major ? 1 : metrics_.columns;
    const int row = std::clamp(current, 0, last);
    if (photos_ && (key == VK_UP || key == VK_DOWN || key == VK_PRIOR || key == VK_NEXT)) {
        if (current < 0) return 0;
        const auto rc = photos_->Cell(row);
        const bool up = key == VK_UP || key == VK_PRIOR;
        const float page = viewport_.bottom - viewport_.top;
        const float step = key == VK_PRIOR || key == VK_NEXT ?
            std::max(0.0f, page - (rc.bottom - rc.top)) : 0.0f;
        const float y = up ? std::max(0.0f, std::nextafter(rc.top, -1.0f) - step) : rc.bottom + step;
        return photos_->At((rc.left + rc.right) * 0.5f, y, true);
    }
    switch (key) {
    case VK_LEFT:  return std::max(0, row - horizontal);
    case VK_RIGHT: return current < 0 ? 0 : std::min(last, row + horizontal);
    case VK_UP:    return std::max(0, row - vertical);
    case VK_DOWN:  return current < 0 ? 0 : std::min(last, row + vertical);
    case VK_PRIOR: return std::clamp(current - PageDelta(), 0, last);
    case VK_NEXT:  return std::clamp(current + PageDelta(), 0, last);
    case VK_HOME:  return 0;
    case VK_END:   return last;
    default:       return -1;
    }
}

int ViewLayout::PageDelta() const noexcept {
    if (metrics_.column_major) return std::max(1, metrics_.rows_per_column);
    const float height = viewport_.bottom - viewport_.top;
    const int rows = std::max(1, static_cast<int>(height / metrics_.cell_height) - 1);
    return rows * metrics_.columns;
}

} // namespace pulse::ui

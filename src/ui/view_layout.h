// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once

#include "../model/view_mode.h"
#include <d2d1.h>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace pulse::ui {

using model::ViewMode;

using model::ViewModeName;
using model::ParseViewMode;
using model::ViewModeIndex;
using model::ViewModeFromIndex;
std::optional<ViewMode> ViewModeForWheel(ViewMode mode, int delta, int& remainder) noexcept;
bool ShowsColumnHeader(ViewMode mode) noexcept;
bool UsesThumbnails(ViewMode mode) noexcept;
bool ShowsFolderSize(ViewMode mode) noexcept;

enum class GroupMode { Auto, None, DateModified, Type, Size };

// Reserve a marquee gutter before the name and before the scrollbar.
D2D1_RECT_F DetailsContentRect(D2D1_RECT_F bounds, float scale) noexcept;

struct ViewLayoutMetrics {
    float cell_width = 0.0f;
    float cell_height = 0.0f;
    float icon_size = 0.0f;
    int columns = 1;
    int rows_per_column = 1;
    bool column_major = false;
};

struct DateGroup {
    int first = 0;
    int count = 0;
    unsigned char bucket = 0;
    std::wstring label; // Empty labels use the localized date/folder/file bucket.
    GroupMode mode = GroupMode::DateModified;
};

constexpr float kDateGroupHeaderDip = 36.0f;
constexpr float kGroupExpansionMs = 200.0f;

// Prefixes in row units keep grouped geometry independent of DPI and row height.
struct FileGroupPositions {
    struct Group {
        float preceding_rows = 0.0f;
        float expansion = 1.0f;
        int visible_end = 0;
        bool collapsed = false;
    };
    std::vector<Group> groups;
    float painted_rows = 0.0f;
    int visible_rows = 0;
    bool animating = false;
    bool any_collapsed = false;
    bool any_expanded = false;

    int ToGroupedRow(const std::vector<DateGroup>& source, int row) const noexcept;
    int ToVisibleRow(const std::vector<DateGroup>& source, int row) const noexcept;
};

class PhotoLayout;

// Coordinates returned by ItemRect are in the same pixel space as viewport.
// Fixed grids are computed directly. Photos share a virtual row index.
class ViewLayout {
public:
    ViewLayout(ViewMode mode, D2D1_RECT_F viewport, size_t item_count,
               float scroll_x, float scroll_y, float scale,
               float row_height_dip = 0.0f,
               const std::vector<DateGroup>* date_groups = nullptr,
               const FileGroupPositions* positions = nullptr, bool paint_groups = false,
               std::shared_ptr<const PhotoLayout> photos = {});

    ViewMode Mode() const noexcept { return mode_; }
    const ViewLayoutMetrics& Metrics() const noexcept { return metrics_; }
    float ContentWidth() const noexcept { return content_width_; }
    float ContentHeight() const noexcept { return content_height_; }
    float MaxScrollX() const noexcept;
    float MaxScrollY() const noexcept;
    D2D1_RECT_F ItemRect(int view_index) const noexcept;
    D2D1_RECT_F ClippedItemRect(int row) const noexcept;
    D2D1_RECT_F GroupHeaderRect(size_t group_index) const noexcept;
    D2D1_RECT_F GroupContentRect(size_t group_index) const noexcept;
    std::pair<size_t, size_t> VisibleGroups() const noexcept;
    std::pair<int, int> VisibleGroupRows(size_t group_index) const noexcept;
    int GroupHeaderHit(float x, float y) const noexcept;
    float GroupExpansion(size_t group_index) const noexcept;
    size_t GroupForRow(int grouped_row) const noexcept;
    D2D1_RECT_F IconRect(int view_index) const noexcept;
    D2D1_RECT_F NameRect(int view_index) const noexcept;
    D2D1_RECT_F FolderSizeRect(int view_index) const noexcept;
    bool IsStripedRow(int view_index) const noexcept;
    int HitTest(float x, float y) const noexcept;
    std::pair<int, int> VisibleRange() const noexcept;
    int IndexForKey(int current, WPARAM key) const noexcept;

private:
    int PageDelta() const noexcept;
    size_t GroupAtY(float y) const noexcept;
    ViewMode mode_ = ViewMode::Details;
    D2D1_RECT_F viewport_{};
    size_t count_ = 0;
    float scroll_x_ = 0.0f;
    float scroll_y_ = 0.0f;
    float scale_ = 1.0f;
    ViewLayoutMetrics metrics_{};
    float content_width_ = 0.0f;
    float content_height_ = 0.0f;
    const std::vector<DateGroup>* date_groups_ = nullptr;
    const FileGroupPositions* positions_ = nullptr;
    bool paint_groups_ = false;
    std::shared_ptr<const PhotoLayout> photos_;
};

} // namespace pulse::ui

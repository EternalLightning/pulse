// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once
#include <array>
#include <span>

namespace pulse::model {

enum class SortColumn { Name, Mtime, Type, Size, Path };
enum class SortDirection { Asc, Desc };

struct SortLevel {
    SortColumn column = SortColumn::Name;
    SortDirection direction = SortDirection::Asc;
    bool operator==(const SortLevel&) const = default;
};

// The first column remains the driver for grouping and folder placement.
class SecondarySort {
public:
    constexpr std::span<const SortLevel> Levels() const { return {levels_.data(), count_}; }
    constexpr bool operator==(const SecondarySort&) const = default;

    constexpr int Priority(SortColumn primary, SortColumn column) const {
        if (primary == column) return 1;
        for (unsigned i = 0; i < count_; ++i)
            if (levels_[i].column == column) return static_cast<int>(i) + 2;
        return 0;
    }

    constexpr bool Append(SortColumn primary, SortLevel level) {
        if (count_ == levels_.size() || Priority(primary, level.column) ||
            static_cast<unsigned>(level.column) > static_cast<unsigned>(SortColumn::Path) ||
            (level.direction != SortDirection::Asc && level.direction != SortDirection::Desc)) return false;
        levels_[count_++] = level;
        return true;
    }

    constexpr void ToggleOrAppend(SortColumn primary, SortColumn column) {
        for (unsigned i = 0; i < count_; ++i) {
            if (levels_[i].column != column) continue;
            auto& direction = levels_[i].direction;
            direction = direction == SortDirection::Asc ? SortDirection::Desc : SortDirection::Asc;
            return;
        }
        Append(primary, {column, SortDirection::Asc});
    }

private:
    std::array<SortLevel, static_cast<unsigned>(SortColumn::Path)> levels_{};
    unsigned count_ = 0;
};

} // namespace pulse::model

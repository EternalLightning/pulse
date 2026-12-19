// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "fs_snapshot.h"
#include <array>
#include <atomic>

namespace pulse::fs {

enum class PaneDifference : uint8_t {
    Match, Equal, BothFolders, LeftOnly, RightOnly, Newer, Older, Size, Type, Content, Unverified, Ambiguous
};

constexpr bool IsUnverified(PaneDifference value) {
    return value == PaneDifference::Unverified || value == PaneDifference::Ambiguous;
}

constexpr bool IsDifference(PaneDifference value) {
    return value != PaneDifference::Match && value != PaneDifference::Equal &&
        value != PaneDifference::BothFolders && !IsUnverified(value);
}

struct PaneDifferences {
    std::vector<PaneDifference> rows;
    bool Include(size_t index) const {
        return index < rows.size() && (IsDifference(rows[index]) || IsUnverified(rows[index]));
    }
};

struct PaneComparison {
    std::array<PaneDifferences, 2> sides;
    size_t differences = 0;
    size_t unverified = 0;
};

// Both vectors retain source indices. Paired differences count once in the summary.
PaneComparison ComparePaneSnapshots(const std::array<SnapshotPtr, 2>& snapshots,
    const std::array<std::wstring, 2>& paths, bool content, const std::atomic_bool& cancelled);

} // namespace pulse::fs

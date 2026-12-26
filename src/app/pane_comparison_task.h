// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "../fs/pane_comparison.h"

namespace pulse::app {
struct Tab;

struct PanePairStamp {
    std::array<uint64_t, 2> ids{}, revisions{};
    std::array<std::wstring, 2> paths;
    bool operator==(const PanePairStamp&) const = default;
};

bool IsUsablePaneFolder(const Tab* tab);
bool CanComparePane(const Tab* tab);

class PaneComparisonTask {
public:
    PaneComparisonTask(PanePairStamp pair, const std::array<Tab*, 2>& tabs, bool compare_content);
    bool Current(const std::array<Tab*, 2>& tabs) const;
    std::shared_ptr<const fs::PaneComparison> Execute() const noexcept;

    const bool content;
    std::atomic_bool cancelled = false;

private:
    const PanePairStamp pair_;
    const std::array<fs::SnapshotPtr, 2> snapshots_;
};
} // namespace pulse::app

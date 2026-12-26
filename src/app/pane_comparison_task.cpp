// SPDX-License-Identifier: Apache-2.0
#include "pane_comparison_task.h"
#include "app_model.h"

namespace pulse::app {
bool IsUsablePaneFolder(const Tab* tab) {
    return tab && !tab->current_path.empty() && !fs::IsVirtualPath(tab->current_path) &&
        !tab->listing_failed;
}

bool CanComparePane(const Tab* tab) {
    return IsUsablePaneFolder(tab) && !tab->loading && !tab->snapshot_provisional &&
        tab->snapshot && tab->snapshot_path == tab->current_path &&
        !tab->FlatView() && tab->archive_file.empty() && !tab->net_readonly;
}

PaneComparisonTask::PaneComparisonTask(PanePairStamp pair, const std::array<Tab*, 2>& tabs, bool compare_content)
    : content(compare_content), pair_(std::move(pair)), snapshots_{tabs[0]->snapshot, tabs[1]->snapshot} {}

bool PaneComparisonTask::Current(const std::array<Tab*, 2>& tabs) const {
    for (size_t i = 0; i < tabs.size(); ++i) {
        const auto* tab = tabs[i];
        if (!CanComparePane(tab) || snapshots_[i] != tab->snapshot || pair_.ids[i] != tab->network_identity ||
            pair_.paths[i] != tab->current_path || pair_.revisions[i] != tab->navigation_revision) return false;
    }
    return true;
}

std::shared_ptr<const fs::PaneComparison> PaneComparisonTask::Execute() const noexcept {
    if (cancelled.load()) return {};
    try {
        return std::make_shared<fs::PaneComparison>(fs::ComparePaneSnapshots(snapshots_, pair_.paths, content, cancelled));
    } catch (...) {
        return {};
    }
}
} // namespace pulse::app

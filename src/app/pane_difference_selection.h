// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "pane_projection_internal.h"

namespace pulse::app {
struct DifferenceSelection {
    std::atomic_bool cancelled = false;
    std::shared_ptr<const fs::PaneDifferences> differences;
    PaneSelectionProjection projection;
    uint64_t identity = 0;
    uint64_t navigation = 0;
    uint64_t revision = 0;
    std::unordered_set<int> selected;
    int focus = -1;
    bool all = false;
    bool ready = false;

    void Build();
    bool Apply(Tab& tab, const PlacesCatalog& places);
};

std::shared_ptr<DifferenceSelection> PrepareDifferenceSelection(const Tab& tab, const PlacesCatalog& places);
} // namespace pulse::app

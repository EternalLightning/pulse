// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "app_model.h"

namespace pulse::app {
// Only published rows and a snapshot-based fallback may be consumed by a worker.
// The live projection and its pending replacement remain private to the tab.
struct PaneSelectionProjection {
    std::shared_ptr<const std::vector<int>> filtered;
    std::shared_ptr<const std::vector<int>> reverse;
    FileGroupState::Groups groups;
    std::shared_ptr<const ui::FileGroupPositions> positions;
    std::function<void(std::vector<int>&, const std::atomic_bool&)> filter;
    std::function<bool(const Tab&, const PlacesCatalog&)> current;
};

PaneSelectionProjection CaptureSelectionProjection(const Tab& tab, const PlacesCatalog& places);
} // namespace pulse::app

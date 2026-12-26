// SPDX-License-Identifier: Apache-2.0
#include "pane_difference_selection.h"
#include "../fs/pane_comparison.h"

namespace pulse::app {
std::shared_ptr<DifferenceSelection> PrepareDifferenceSelection(const Tab& tab, const PlacesCatalog& places) {
    auto job = std::make_shared<DifferenceSelection>();
    job->differences = tab.comparison;
    job->projection = CaptureSelectionProjection(tab, places);
    job->identity = tab.network_identity;
    job->navigation = tab.navigation_revision;
    job->revision = tab.selection_revision;
    return job;
}

void DifferenceSelection::Build() {
    if (cancelled.load() || !differences) return;
    try {
        std::vector<int> matches;
        if (projection.filter) projection.filter(matches, cancelled);
        const auto& rows = differences->rows;
        const auto* indices = projection.filter ? &matches : projection.filtered.get();
        const auto count = indices ? indices->size() : rows.size();
        const auto source = [&](size_t i) { return indices ? (*indices)[i] : static_cast<int>(i); };
        // Count before allocating nodes. A full selection needs no per-row storage.
        size_t needed = 0;
        for (size_t i = 0; i < count; ++i) {
            if ((i & 1023) == 0 && cancelled.load()) return;
            if (fs::IsDifference(rows[source(i)])) ++needed;
        }
        const auto& positions = projection.positions;
        all = needed && needed == rows.size() && !positions;
        if (all) focus = 0;
        else if (needed) {
            selected.reserve(needed);
            for (size_t i = 0; i < count; ++i) {
                if ((i & 1023) == 0 && cancelled.load()) return;
                const int index = source(i);
                if (!fs::IsDifference(rows[index])) continue;
                if (positions && (!projection.reverse ||
                    positions->ToVisibleRow(*projection.groups, (*projection.reverse)[index]) < 0)) continue;
                if (focus < 0) focus = index;
                selected.insert(index);
            }
        }
        ready = true;
    } catch (...) {
        ready = false;
    }
}

bool DifferenceSelection::Apply(Tab& tab, const PlacesCatalog& places) {
    if (!ready || cancelled.load() || differences != tab.comparison ||
        tab.network_identity != identity || tab.navigation_revision != navigation ||
        tab.selection_revision != revision || !projection.current(tab, places) ||
        static_cast<size_t>(tab.CountBound()) != differences->rows.size()) return false;
    ++tab.selection_revision;
    tab.all_selected = all;
    tab.selected.swap(selected);
    tab.selected_index = tab.selection_anchor = focus;
    return true;
}

} // namespace pulse::app

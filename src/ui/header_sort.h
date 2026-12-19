// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "sort_types.h"

namespace pulse::ui {

inline void ApplyHeaderSort(SortColumn& primary, SortDirection& direction, model::SecondarySort& secondary,
                            SortColumn clicked, bool extend) {
    if (extend && clicked != primary) {
        secondary.ToggleOrAppend(primary, clicked);
        return;
    }
    if (!extend) secondary = {};
    direction = HeaderSortDirection(primary, direction, clicked);
    primary = clicked;
}

} // namespace pulse::ui

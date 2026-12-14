// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once
#include "../model/sort_types.h"

namespace pulse::ui {
using model::SortColumn;
using model::SortDirection;

constexpr SortDirection HeaderSortDirection(SortColumn current, SortDirection direction, SortColumn clicked) {
    return current == clicked && direction == SortDirection::Asc ? SortDirection::Desc : SortDirection::Asc;
}
} // namespace pulse::ui

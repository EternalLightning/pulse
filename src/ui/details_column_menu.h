// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "../model/details_columns.h"
#include <windows.h>
#include <optional>

namespace pulse::ui {

class FluentMenu;

std::optional<model::DetailsColumnPrefs> TrackDetailsColumnMenu(FluentMenu& menu, POINT point,
    const model::DetailsColumnPrefs& columns, bool status_column);

} // namespace pulse::ui

// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <d2d1.h>
#include <unordered_map>
#include <vector>

namespace pulse::ui {

using RowTagDots = std::unordered_map<int, std::vector<D2D1_COLOR_F>>;

} // namespace pulse::ui

// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "duplicate_scan.h"
#include <span>

namespace pulse::app {

std::shared_ptr<ops::DuplicateBatch> BuildDuplicateBatch(std::span<const DuplicateGroup> groups);

} // namespace pulse::app

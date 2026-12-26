// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "delete_service.h"
#include "duplicate_batch.h"
#include <set>
#include <string_view>

namespace pulse::ops {

// The flattened targets must exactly match the submitted extras. A path
// appearing anywhere twice could otherwise select a keeper for recycling.
inline bool MatchesDuplicatePlan(const DuplicateBatch& batch, const DeletePlan& plan) {
    if (batch.groups.empty()) return false;
    std::set<std::wstring_view> paths;
    size_t cursor = 0;
    for (const auto& group : batch.groups) {
        if (group.extras.empty() || !paths.insert(group.keeper.path).second) return false;
        for (const auto& file : group.extras) {
            if (cursor >= plan.targets.size() || !paths.insert(file.path).second ||
                file.identity == group.keeper.identity) return false;
            const auto& target = plan.targets[cursor++];
            if (target.path != file.path || target.physical_paths.size() != 1 ||
                target.physical_paths.front() != file.path) return false;
        }
    }
    return cursor == plan.targets.size();
}

} // namespace pulse::ops

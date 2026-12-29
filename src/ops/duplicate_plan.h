// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "delete_service.h"
#include "duplicate_batch.h"
#include <cstring>
#include <set>
#include <string_view>

namespace pulse::ops {

// Check aliases across the entire batch, including keepers in later groups.
inline bool MatchesDuplicatePlan(const DuplicateBatch& batch, const DeletePlan& plan) {
    if (batch.groups.empty()) return false;
    std::set<std::wstring_view> paths;
    const auto less = [](const FILE_ID_INFO& a, const FILE_ID_INFO& b) {
        if (a.VolumeSerialNumber != b.VolumeSerialNumber) return a.VolumeSerialNumber < b.VolumeSerialNumber;
        return std::memcmp(&a.FileId, &b.FileId, sizeof(FILE_ID_128)) < 0;
    };
    std::set<FILE_ID_INFO, decltype(less)> identities(less);
    const auto unique = [&](const DuplicateMember& member) {
        return member.identity.extended && member.identity.Valid() && paths.insert(member.path).second &&
            identities.insert(member.identity.value).second;
    };
    size_t cursor = 0;
    for (const auto& group : batch.groups) {
        if (group.extras.empty() || !unique(group.keeper)) return false;
        for (const auto& file : group.extras) {
            if (cursor >= plan.targets.size() || !unique(file)) return false;
            const auto& target = plan.targets[cursor++];
            if (target.path != file.path || target.physical_paths.size() != 1 ||
                target.physical_paths.front() != file.path) return false;
        }
    }
    return cursor == plan.targets.size();
}

} // namespace pulse::ops

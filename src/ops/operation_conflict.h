// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once

#include <windows.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace pulse::ops {

enum class DestinationLinkKind { DirectorySymbolicLink, Junction, FileSymbolicLink, HardLink };

struct DestinationLinkImpact {
    DestinationLinkKind kind = DestinationLinkKind::HardLink;
    std::wstring path;
    std::wstring resolved_path;
    DWORD link_count = 0;
};

enum class ConflictChoice { Cancel, Replace, Skip, KeepBoth, Continue, EditName };

struct NameInput;

struct ConflictRowInfo {
    uint64_t row_id = 0; // stable within this task's immutable transfer plan
    std::wstring source;
    std::wstring destination;
    uint64_t source_size = 0;
    uint64_t destination_size = 0;
    FILETIME source_modified{};
    FILETIME destination_modified{};
    bool source_is_directory = false;
    bool destination_is_directory = false;
    bool source_is_reparse = false;
    bool destination_is_reparse = false;
};

struct ConflictResolution {
    uint64_t row_id = 0;
    ConflictChoice choice = ConflictChoice::Skip;
};

inline bool ValidConflictResolutions(const std::vector<ConflictRowInfo>& offered_rows,
                                    const std::vector<ConflictResolution>& resolutions) {
    if (offered_rows.empty() || resolutions.size() != offered_rows.size()) return false;
    std::set<uint64_t> offered, selected;
    for (const auto& row : offered_rows)
        if (!row.row_id || !offered.insert(row.row_id).second) return false;
    for (const auto& row : resolutions) {
        if ((row.choice != ConflictChoice::Replace && row.choice != ConflictChoice::Skip &&
             row.choice != ConflictChoice::KeepBoth) || !selected.insert(row.row_id).second ||
            !offered.contains(row.row_id)) return false;
    }
    return true;
}

struct ConflictItemInfo {
    uint64_t token = 0;
    uint64_t task_id = 0;
    std::wstring source;
    std::wstring destination;
    uint64_t source_size = 0;
    uint64_t destination_size = 0;
    FILETIME source_modified{};
    FILETIME destination_modified{};
    bool source_is_directory = false;
    bool destination_is_directory = false;
    size_t remaining = 0;
    bool link_confirmation = false;
    bool rename = false;
    std::vector<ConflictRowInfo> rows; // ordinary conflicts only; worker-created immutable snapshot
    DestinationLinkImpact link_impact;
    std::function<bool()> still_valid; // status/token only; never filesystem work
    std::shared_ptr<const NameInput> name_input; // Only a user-initiated, single-item rename.
};

} // namespace pulse::ops

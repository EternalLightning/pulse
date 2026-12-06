// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once
#include "../fs/fs_enum.h"
#include <string>
#include <vector>

namespace pulse::app {

struct EntryRenameHint {
    std::wstring old_name;
    std::wstring new_name;
};

// Ordinary lists use exact physical leaf names; Flat View uses full paths.
void FollowEntryRenames(const std::vector<EntryRenameHint>& renames,
                       const std::vector<fs::DirEntry>& fresh,
                       std::vector<std::wstring>& selected_names, std::wstring& focus_name,
                       bool full_paths = false);
void PruneEntryRenames(std::vector<EntryRenameHint>& renames,
                      const std::vector<fs::DirEntry>& fresh, bool full_paths = false);

} // namespace pulse::app

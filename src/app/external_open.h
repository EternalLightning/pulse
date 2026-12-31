// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once
#include "app_prefs.h"
#include <windows.h>
#include <optional>
#include <cstdint>
#include <string>
#include <vector>

namespace pulse {

struct ResolvedOpenTarget {
    std::wstring folder;
    std::wstring file_path;
    std::wstring file_leaf;
    bool this_pc = false;
    std::optional<POINT> detach_point;
};

ResolvedOpenTarget ResolveOpenTarget(std::wstring path);

namespace app {

struct ExternalOpenResult {
    uint64_t sequence = 0;
    ExternalOpenMode mode = ExternalOpenMode::ReuseOpenedLocation;
    bool resolution_complete = false;
    ResolvedOpenTarget target;
    uint64_t startup_tab_identity = 0;
    uint64_t startup_navigation_revision = 0;
    uint64_t takeover_token = 0;
    std::vector<std::wstring> selected_paths;
    unsigned selection_flags = 0;
};

} // namespace app
} // namespace pulse

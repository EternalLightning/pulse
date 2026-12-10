// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
#pragma once

#include <windows.h>
#include <oleidl.h>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace pulse {
namespace app { struct Pane; class WorkerPool; }

constexpr UINT WM_HEADER_DROP_RESULT = WM_APP + 71;

struct HeaderDropResult {
    app::Pane* pane = nullptr;
    int pane_slot = -1;
    std::weak_ptr<void> pane_lifetime;
    uint64_t view_generation = 0;
    std::wstring pane_path;
    std::wstring folder;
    std::vector<std::wstring> sources;
    DWORD accepted_effect = DROPEFFECT_NONE;
    DWORD fallback_effect = DROPEFFECT_NONE;
};

struct HeaderDropQueryState {
    std::mutex mutex;
    uint64_t generation = 0;
    std::optional<HeaderDropResult> result;
    uint64_t hint_generation = 0;
    std::vector<std::wstring> hint_sources;
    std::wstring folder_hint;
    bool hint_ready = false;
};

void ClearHeaderDropHint(HeaderDropQueryState& state);
std::wstring HeaderDropHint(std::shared_ptr<HeaderDropQueryState> state, app::WorkerPool& worker,
                            HWND hwnd, const std::vector<std::wstring>& sources);
} // namespace pulse

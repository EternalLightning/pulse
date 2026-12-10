// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "app_drag_hint.h"
#include "app_worker.h"
#include "../ui/drag_drop.h"

namespace pulse {

void ClearHeaderDropHint(HeaderDropQueryState& state) {
    std::lock_guard lock(state.mutex);
    ++state.hint_generation;
    state.hint_sources.clear();
    state.folder_hint.clear();
    state.hint_ready = false;
}

std::wstring HeaderDropHint(std::shared_ptr<HeaderDropQueryState> state, app::WorkerPool& worker,
                            HWND hwnd, const std::vector<std::wstring>& sources) {
    if (sources.empty()) return {};
    uint64_t generation = 0;
    bool start = false;
    {
        std::lock_guard lock(state->mutex);
        if (state->hint_sources != sources) {
            generation = ++state->hint_generation;
            state->hint_sources = sources;
            state->folder_hint.clear();
            state->hint_ready = false;
            start = true;
        }
    }
    if (start) {
        const std::weak_ptr<HeaderDropQueryState> weak = state;
        const bool accepted = worker.EnqueueIo([weak, hwnd, generation, sources] {
            const auto cancelled = [weak, generation] {
                const auto current = weak.lock();
                if (!current) return true;
                std::lock_guard lock(current->mutex);
                return current->hint_generation != generation;
            };
            auto folder = ui::FirstDroppableFolder(sources, cancelled);
            if (const auto current = weak.lock()) {
                std::lock_guard lock(current->mutex);
                if (current->hint_generation != generation) return;
                current->folder_hint = std::move(folder);
                current->hint_ready = true;
                PostMessageW(hwnd, WM_HEADER_DROP_RESULT, 0, 0);
            }
        });
        if (!accepted) {
            std::lock_guard lock(state->mutex);
            if (state->hint_generation == generation) state->hint_sources.clear();
        }
    }
    std::lock_guard lock(state->mutex);
    if (!state->folder_hint.empty()) return state->folder_hint;
    for (const auto& source : sources)
        if (ui::LooksLikeFolderShortcut(source)) return source;
    // Pending metadata is a navigation hint; the final drop validates it again.
    return state->hint_ready ? std::wstring() : sources.front();
}

} // namespace pulse

// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once

#include <windows.h>
#include <cstdint>
#include <memory>
#include <vector>
#include "tab_transfer.h"
#include "../ui/binary_transition.h"

namespace pulse {
struct TabDragGeometry;
namespace ui { struct WindowViewModel; }

struct TabDrag {
    bool pending = false;
    bool active = false;
    bool from_chip = false;
    int group_id = 0;
    int index = -1;
    POINT press{};
    const app::LayoutTab* source = nullptr;
    std::vector<const app::LayoutTab*> order;
    int run_length = 1;
    POINT point{};
    TabDrop drop;
    int candidate = -1;
    uint64_t due = 0;
    ui::BinaryTransition lift;
    std::shared_ptr<TabDragGeometry> geometry;
};

void FillTabStripView(const AppState& s, ui::WindowViewModel& vm);
void FillTabDragFeedback(const AppState& s, ui::WindowViewModel& vm);
bool UpdateTabDrag(AppState& s, int x, int y);
bool TickTabDrag(AppState& s, uint64_t now);
void CommitTabDrag(AppState& s);
void CancelTabDrag(AppState& s);
}

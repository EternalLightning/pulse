// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once

#include <windows.h>
#include <vector>

namespace pulse {
struct AppState;
namespace app { struct LayoutTab; }
namespace ui { struct WindowViewModel; }

struct TabDrag {
    bool pending = false;
    bool active = false;
    bool from_chip = false;
    int group_id = 0;
    int index = -1;
    POINT press{};
    int last_x = 0;
    float press_left = 0, left = 0;
    float flow_left = 0, flow_right = 0;
    float slot_width = 0, pitch = 0;
    float chip_width = 0; // A collapsed group occupies the chip plus its gap.
    int run_start = 0, run_length = 1;
    std::vector<int> order; // Display position to original window tab index.

    const app::LayoutTab* source = nullptr;
    const app::LayoutTab* split_target = nullptr;
    int split_index = -1;
    bool stacked = false;
    POINT split_point{};

    int Position() const;
};

void FillTabStripView(const AppState& s, ui::WindowViewModel& vm);
bool UpdateTabDrag(AppState& s, int x, int y);
void CommitTabDrag(AppState& s);
void CancelTabDrag(AppState& s);
}

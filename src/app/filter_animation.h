// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once
#include "app_model.h"

namespace pulse::app {
inline bool TickFilterAnimation(Pane& pane, bool editing, uint64_t now, bool animate = true) {
    const float target = editing || !pane.view.filter_text.empty() ? 1.0f : 0.0f;
    const float before = pane.filter_expand;
    if (!animate) {
        pane.filter_expand = pane.filter_animation_from = pane.filter_animation_target = target;
        pane.filter_animation_start = now;
        return before != pane.filter_expand;
    }
    // Retarget from this instant, even when no frame sampled the previous track.
    ui::BinaryTransition motion{pane.filter_expand, pane.filter_animation_from,
        pane.filter_animation_target, pane.filter_animation_start, true};
    motion.Tick(target != 0.0f, now, true, ui::kFilterRevealDurationMs);
    pane.filter_expand = motion.value;
    pane.filter_animation_from = motion.from;
    pane.filter_animation_target = motion.target;
    pane.filter_animation_start = motion.started;
    return before != pane.filter_expand;
}
}

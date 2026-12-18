// SPDX-License-Identifier: Apache-2.0
#pragma once

namespace pulse::app {
// Mouse gestures use values outside the Windows virtual-key range.
inline constexpr unsigned kMiddleClick = 0x100;
inline constexpr unsigned kDoubleClick = 0x101;
inline constexpr unsigned kDragHover = 0x102;

constexpr bool IsMouseGesture(unsigned key) {
    return key == kMiddleClick || key == kDoubleClick || key == kDragHover;
}

struct CommandShortcut {
    unsigned key = 0;
    bool ctrl = false;
    bool shift = false;
    bool alt = false;
    bool operator==(const CommandShortcut&) const = default;
};

struct CommandShortcutOverride {
    int command = 0;
    CommandShortcut shortcut; // A zero key explicitly removes the default binding.
};
} // namespace pulse::app

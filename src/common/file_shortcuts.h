// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <windows.h>
#include <string>

namespace pulse {

struct KeyChord {
    unsigned key = 0;
    bool ctrl = false;
    bool shift = false;
    bool alt = false;
    bool operator==(const KeyChord&) const = default;
};

namespace file_keys {
inline constexpr KeyChord Cut{'X', true};
inline constexpr KeyChord Copy{'C', true};
inline constexpr KeyChord Paste{'V', true};
inline constexpr KeyChord Rename{VK_F2};
inline constexpr KeyChord Delete{VK_DELETE};
inline constexpr KeyChord Refresh{VK_F5};
inline constexpr KeyChord NewFolder{VK_F7};
inline constexpr KeyChord CopyPath{'C', true, true};
inline constexpr KeyChord Properties{VK_RETURN, false, false, true};
inline constexpr KeyChord Undo{'Z', true};
inline constexpr KeyChord NewFolderAlternate{'N', true, true};
inline constexpr KeyChord RefreshAlternate{'R', true};
inline constexpr KeyChord Back{VK_BACK};
inline constexpr KeyChord SelectAll{'A', true};
inline constexpr KeyChord DeletePermanently{VK_DELETE, false, true};
inline constexpr KeyChord Open{VK_RETURN};

constexpr bool IsPreviewFind(KeyChord chord) {
    return chord.key == VK_F3 && !chord.ctrl && !chord.alt;
}
} // namespace file_keys

inline std::wstring ModifierText(KeyChord shortcut) {
    std::wstring text;
    if (shortcut.ctrl) text += L"Ctrl+";
    if (shortcut.alt) text += L"Alt+";
    if (shortcut.shift) text += L"Shift+";
    return text;
}

inline std::wstring KeyChordText(KeyChord shortcut) {
    if (!shortcut.key) return {};
    auto text = ModifierText(shortcut);
    if (shortcut.key >= VK_F1 && shortcut.key <= VK_F24)
        text += L"F" + std::to_wstring(shortcut.key - VK_F1 + 1);
    else if (shortcut.key == VK_RETURN) text += L"Enter";
    else if (shortcut.key == VK_DELETE) text += L"Delete";
    else if (shortcut.key == VK_INSERT) text += L"Insert";
    else if (shortcut.key == VK_SPACE) text += L"Space";
    else if (shortcut.key == VK_TAB) text += L"Tab";
    else if (shortcut.key == VK_ESCAPE) text += L"Esc";
    else if (shortcut.key == VK_BACK) text += L"Backspace";
    else if (shortcut.key == VK_HOME) text += L"Home";
    else if (shortcut.key == VK_END) text += L"End";
    else if (shortcut.key == VK_PRIOR) text += L"PageUp";
    else if (shortcut.key == VK_NEXT) text += L"PageDown";
    else if (shortcut.key == VK_LEFT) text += L"Left";
    else if (shortcut.key == VK_RIGHT) text += L"Right";
    else if (shortcut.key == VK_UP) text += L"Up";
    else if (shortcut.key == VK_DOWN) text += L"Down";
    else text += static_cast<wchar_t>(shortcut.key);
    return text;
}

} // namespace pulse

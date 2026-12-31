// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "../common/localization.h"

namespace pulse::ui {

inline constexpr int kPulseMenuTabBase = 64;
inline constexpr int kPulseMenuRestore = kPulseMenuTabBase + 3;

inline const wchar_t* RestoreMenuLabel() {
    return l10n::Pick(L"恢复默认…", L"Restore defaults…");
}

inline const wchar_t* ResetShortcutsLabel() {
    return l10n::Pick(L"恢复全部快捷键…", L"Reset all shortcuts…");
}

} // namespace pulse::ui

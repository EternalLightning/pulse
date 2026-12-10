// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <windows.h>
#include <string>

namespace pulse::ui {
bool HandleFileNamePaste(HWND edit, UINT message, WPARAM key,
    std::wstring (*read_clipboard)(HWND) = nullptr);
}

// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once
#include <windows.h>
#include <functional>
#include <string>
#include "../ops/clipboard_content.h"

namespace pulse::app {
std::wstring PromptPasteFileName(HWND owner, ops::ClipboardContentKind kind, bool dark, COLORREF accent,
                                 std::wstring* entered = nullptr);
bool PromptNewItemName(HWND owner, const std::wstring& title, bool dark,
                       COLORREF accent, std::wstring& result, size_t max_length = 255,
                       std::wstring initial = {}, bool directory = false);
std::wstring PromptRenameRetry(HWND owner, std::wstring initial, bool directory, bool dark,
                               COLORREF accent, std::function<bool()> still_valid = {});
}

// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "../ops/archive.h"

#include <functional>

namespace pulse::app {
bool ShowArchiveCompressDialog(HWND owner, bool dark, COLORREF accent,
    std::wstring& destination, ops::ArchiveCompressionOptions& options,
    const std::function<bool(HWND, std::wstring&)>& pick_destination);
}

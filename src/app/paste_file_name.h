// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "../common/file_name.h"
#include "../ops/clipboard_content.h"

namespace pulse::app {

inline std::wstring PasteFileName(std::wstring_view input, ops::ClipboardContentKind kind) {
    if (!path::IsValidFileName(input) || kind == ops::ClipboardContentKind::None) return {};
    std::wstring name(input);
    const auto dot = input.rfind(L'.');
    if (kind == ops::ClipboardContentKind::Text) {
        if (dot == std::wstring_view::npos) name += L".txt";
    } else if (dot == std::wstring_view::npos || !path::EqualInsensitive(input.substr(dot), L".png")) {
        name += L".png";
    }
    return name.size() <= 255 ? name : std::wstring{};
}

} // namespace pulse::app

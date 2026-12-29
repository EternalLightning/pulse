// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "path_utils.h"
#include <filesystem>

namespace pulse::path {

// For filesystem entries, including directory names with trailing separators.
// Walks stop at a drive, volume or share root. Do not resolve dot components:
// extended paths can give them literal meaning.
inline std::filesystem::path ParentDirectory(const std::filesystem::path& entry) {
    constexpr auto separators = L"\\/";
    const std::wstring_view text = entry.native();
    const bool extended = text.starts_with(L"\\\\?\\") || text.starts_with(L"\\\\.\\");
    const size_t drive = extended ? 4 : 0;
    size_t root = 0;
    if (text.size() >= drive + 3 && IsDriveRootPath(text.substr(drive, 3))) {
        root = drive + 3;
    } else if (extended && text.substr(4).starts_with(L"Volume{")) {
        const auto end = text.find(L"}\\", 11);
        if (end != text.npos) root = end + 2;
    } else if (extended ? EqualInsensitive(text.substr(4, 4), L"UNC\\")
                        : text.starts_with(L"\\\\") || text.starts_with(L"//")) {
        const auto server = text.find_first_of(separators, extended ? 8 : 2);
        if (server == text.npos) return entry;
        const auto share = text.find_first_of(separators, server + 1);
        if (share == text.npos) return entry;
        root = share;
    }
    if (!root) return entry.parent_path();

    // MSVC parent_path() alone can turn an extended drive root into a bare drive.
    const auto last = text.find_last_not_of(separators);
    if (last < root) return text.substr(0, root);
    const auto slash = text.find_last_of(separators, last);
    return text.substr(0, slash == text.npos || slash < root ? root : slash);
}

} // namespace pulse::path

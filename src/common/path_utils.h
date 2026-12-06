// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

// path_utils.h — Shared path helpers. Header-only on purpose: preview_host /
// shell_host / index host are separate exes and must not gain link dependencies.
#pragma once

#include <string>
#include <string_view>
#include <windows.h>

namespace pulse::path {

inline std::wstring DefaultNavigationRoot() {
    wchar_t windows_path[MAX_PATH]{};
    const UINT length = GetWindowsDirectoryW(windows_path, ARRAYSIZE(windows_path));
    if (length >= 3 && length < ARRAYSIZE(windows_path) &&
        windows_path[1] == L':' && windows_path[2] == L'\\')
        return std::wstring(windows_path, 3);
    return {}; // Empty paths open the existing This PC view.
}

inline bool Exists(std::wstring_view p) {
    const std::wstring path(p);
    return !path.empty() && GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

inline bool EqualInsensitive(std::wstring_view left, std::wstring_view right) {
    return CompareStringOrdinal(left.data(), static_cast<int>(left.size()),
                                right.data(), static_cast<int>(right.size()), TRUE) == CSTR_EQUAL;
}

inline std::wstring_view RelativeDescendantPath(std::wstring_view root, std::wstring_view full) {
    while (root.ends_with(L'\\')) root.remove_suffix(1);
    if (root.empty() || full.size() <= root.size() || full[root.size()] != L'\\' ||
        !EqualInsensitive(root, full.substr(0, root.size()))) return {};
    return full.substr(root.size() + 1);
}

inline std::wstring_view RelativeParentPath(std::wstring_view root, std::wstring_view full) {
    const auto relative = RelativeDescendantPath(root, full);
    const auto separator = relative.find_last_of(L'\\');
    return separator == std::wstring_view::npos ? std::wstring_view{} : relative.substr(0, separator);
}

// Shell APIs (SHCreateItemFromParsingName, IFileOperation, SHGetFileInfo)
// reject \\?\ extended paths even for short paths, while the fs layer hands
// them out for long-path support. \\?\UNC\server\share -> \\server\share,
// \\?\C:\dir -> C:\dir.
inline std::wstring StripExtendedPathPrefix(std::wstring_view p) {
    if (p.starts_with(L"\\\\?\\UNC\\"))
        return std::wstring(L"\\\\") + std::wstring(p.substr(8));
    if (p.starts_with(L"\\\\?\\")) return std::wstring(p.substr(4));
    return std::wstring(p);
}

inline bool IsDriveRootPath(std::wstring_view p) {
    if (p.starts_with(L"\\\\?\\")) p.remove_prefix(4);
    if (p.size() != 2 && p.size() != 3) return false;
    const bool letter = (p[0] >= L'A' && p[0] <= L'Z') || (p[0] >= L'a' && p[0] <= L'z');
    return letter && p[1] == L':' &&
        (p.size() == 2 || p[2] == L'\\' || p[2] == L'/');
}

} // namespace pulse::path

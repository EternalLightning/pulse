// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <string>
#include <string_view>
#include "path_utils.h"

namespace pulse::path {

inline void NormalizeSeparators(std::wstring& value) {
    std::replace(value.begin(), value.end(), L'/', L'\\');
}

inline void NormalizeDirectorySeparators(std::wstring& value) {
    NormalizeSeparators(value);
    while (value.size() > 3 && value.back() == L'\\' && !IsDriveRootPath(value)) value.pop_back();
}

// The caller validates the relative name. Preserve dot segments and the
// directory's existing namespace prefix, including extended UNC paths.
inline std::wstring JoinRelativePath(std::wstring_view directory, std::wstring_view relative) {
    std::wstring result;
    result.reserve(directory.size() + 1 + relative.size());
    result.append(directory);
    if (!relative.empty() && !result.empty() && result.back() != L'\\' && result.back() != L'/')
        result.push_back(L'\\');
    result.append(relative);
    NormalizeSeparators(result);
    return result;
}

// For absolute filesystem paths only. Extended Win32 paths require native
// separators even when the caller already supplied the prefix.
inline std::wstring ExtendedAbsolutePath(std::wstring value) {
    NormalizeSeparators(value);
    if (value.starts_with(L"\\\\?\\")) return value;
    if (value.starts_with(L"\\\\")) value.replace(0, 2, L"\\\\?\\UNC\\");
    else value.insert(0, L"\\\\?\\");
    return value;
}

} // namespace pulse::path

// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "../common/native_path.h"
#include <algorithm>
#include <filesystem>
#include <string>

namespace pulse::ops {

inline void NormalizeArchiveKey(std::wstring& key) {
    std::replace(key.begin(), key.end(), L'\\', L'/');
}

// Archive keys use '/', which Win32 does not translate under the extended path prefix.
inline std::filesystem::path ArchiveMemberPath(const std::filesystem::path& root, const std::wstring& member) {
    return pulse::path::JoinRelativePath(root.native(), member);
}

} // namespace pulse::ops

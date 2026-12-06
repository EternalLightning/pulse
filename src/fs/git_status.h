// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <windows.h>

namespace pulse::fs {

struct GitNameLess {
    using is_transparent = void;
    bool operator()(std::wstring_view left, std::wstring_view right) const {
        return CompareStringOrdinal(left.data(), static_cast<int>(left.size()), right.data(),
            static_cast<int>(right.size()), TRUE) == CSTR_LESS_THAN;
    }
};

using GitStatuses = std::map<std::wstring, wchar_t, GitNameLess>;

GitStatuses ParseGitStatuses(std::string_view output, std::wstring_view folder_prefix);
std::shared_ptr<const GitStatuses> ReadGitStatuses(const std::wstring& root, const std::wstring& folder,
    const std::function<bool()>& cancelled);

} // namespace pulse::fs

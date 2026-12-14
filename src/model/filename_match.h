// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "search_expression.h"
#include <algorithm>

namespace pulse::index {

struct FilenameView {
    std::wstring_view name;
    bool is_dir;
    uint64_t size;
    uint64_t modified; // FILETIME, 0 if unavailable
    std::wstring_view alternate_name{};
};

// An index may need to walk parents to construct a path. Request it only for a path term.
template<class Path>
inline bool MatchFilename(const CompiledQuery& query, const FilenameView& file, Path path) {
    const auto length = static_cast<uint32_t>(file.name.size());
    const auto matches = [&](const Term& term) {
        if (!term.exts.empty() && MatchExt(file.name.data(), length, term) == term.ext_not) return false;
        if (term.size_how != SizeHow::Any && MatchSize(file.size, term) == term.size_not) return false;
        if (term.date_how != DateHow::Any &&
            (file.modified && MatchDate(file.modified, term)) == term.date_not) return false;
        const bool name = term.name_how == NameHow::Any || (term.name_in_path
            ? MatchPath(path(), term)
            : MatchName(file.name.data(), length, term) ||
                (!file.alternate_name.empty() && MatchName(file.alternate_name.data(),
                    static_cast<uint32_t>(file.alternate_name.size()), term)));
        return MatchNameAndType(name, file.is_dir, term);
    };
    for (const auto& group : query.groups)
        if (std::all_of(group.begin(), group.end(), matches)) return true;
    return query.groups.empty();
}

} // namespace pulse::index

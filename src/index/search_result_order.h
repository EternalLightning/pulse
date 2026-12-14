// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once
#include "index_types.h"
#include <algorithm>
#include <cstring>
#include <windows.h>
#include <shlwapi.h>
#include <string_view>

namespace pulse::index {
inline int CompareSearchNames(std::wstring_view a, std::wstring_view b) {
    wchar_t wa[260], wb[260];
    if (a.size() < 259 && b.size() < 259) {
        if (!a.empty()) memcpy(wa, a.data(), a.size() * sizeof(wchar_t));
        wa[a.size()] = 0;
        if (!b.empty()) memcpy(wb, b.data(), b.size() * sizeof(wchar_t));
        wb[b.size()] = 0;
        return StrCmpLogicalW(wa, wb);
    }
    return StrCmpLogicalW(std::wstring(a).c_str(), std::wstring(b).c_str());
}

// Fetch indexed names only when the primary keys tie.
template<class CompareNames>
int CompareSearchOrder(bool a_dir, uint64_t a_size, uint64_t a_mtime,
                       bool b_dir, uint64_t b_size, uint64_t b_mtime,
                       ResultSort sort, bool desc, CompareNames compare_names) {
    if ((sort == ResultSort::Size || sort == ResultSort::Mtime) && a_dir != b_dir)
        return a_dir ? -1 : 1;
    const uint64_t a_value = sort == ResultSort::Size ? a_size : a_mtime;
    const uint64_t b_value = sort == ResultSort::Size ? b_size : b_mtime;
    const int comparison = sort != ResultSort::Name && a_value != b_value
        ? (a_value < b_value ? -1 : 1) : compare_names();
    return desc ? -comparison : comparison;
}

// Include the provider's tie-breaker in less so partitioning preserves page boundaries.
template<class It, class Less>
void SortSearchPage(It begin, It first, It last, It end, Less less) {
    if (last != end) std::nth_element(begin, last, end, less);
    if (first != begin) std::nth_element(begin, first, last, less);
    std::sort(first, last, less);
}
} // namespace pulse::index

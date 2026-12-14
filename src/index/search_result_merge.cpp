// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "search_result_merge.h"
#include "../model/search_expression.h"
#include "search_result_order.h"
#include <algorithm>
#include <numeric>
#include <windows.h>

namespace pulse::index {

SearchResult MergeSearchResults(const Query& query, const SearchResult& local,
                                const SearchResult& network,
                                std::span<const SupplementalFilenameHit> supplemental) {
    SearchResult result;
    result.total = local.total + network.total + supplemental.size();
    result.revision = (std::max)(local.revision, network.revision);
    result.error = local.error ? local.error : network.error;
    result.incomplete = local.incomplete || network.incomplete || result.error != ERROR_SUCCESS;
    result.scanning = local.scanning || network.scanning;
    const size_t provider_count = local.hits.size() + network.hits.size();
    const size_t count = provider_count + supplemental.size();
    const size_t begin = (std::min)(query.offset, count);
    const size_t end = begin + (std::min)(query.limit, count - begin);
    if (begin == end) return result;
    result.hits.reserve(end - begin);
    const auto hit_at = [&](size_t i) -> const Hit& {
        if (i < local.hits.size()) return local.hits[i];
        if (i < provider_count) return network.hits[i - local.hits.size()];
        return supplemental[i - provider_count].hit;
    };
    if (!query.rank && query.sort == ResultSort::Index) {
        for (size_t i = begin; i < end; ++i) result.hits.push_back(hit_at(i));
        return result;
    }
    std::vector<int> scores;
    if (query.rank) {
        const CompiledQuery compiled = ParseQuery(query.needle);
        scores.reserve(count);
        for (size_t i = 0; i < provider_count; ++i) {
            const auto& hit = hit_at(i);
            scores.push_back(RankName(hit.name.data(), static_cast<uint32_t>(hit.name.size()),
                                      hit.is_dir, compiled));
        }
        for (const auto& match : supplemental) scores.push_back(match.rank);
    }
    // The original position makes ties stable even across a partition boundary.
    const auto better = [&](size_t i, size_t j) {
        if (query.rank) {
            if (scores[i] != scores[j]) return scores[i] > scores[j];
        } else {
            const auto& a = hit_at(i);
            const auto& b = hit_at(j);
            const int cmp = CompareSearchOrder(a.is_dir, a.size, a.mtime,
                b.is_dir, b.size, b.mtime, query.sort, query.sort_desc,
                [&] { return StrCmpLogicalW(a.name.c_str(), b.name.c_str()); });
            if (cmp) return cmp < 0;
        }
        return i < j;
    };
    std::vector<size_t> order(count);
    std::iota(order.begin(), order.end(), size_t{0});
    const auto first = order.begin() + static_cast<std::ptrdiff_t>(begin);
    const auto last = order.begin() + static_cast<std::ptrdiff_t>(end);
    if (!std::is_sorted(order.begin(), order.end(), better))
        SortSearchPage(order.begin(), first, last, order.end(), better);
    for (auto it = first; it != last; ++it) result.hits.push_back(hit_at(*it));
    return result;
}

} // namespace pulse::index

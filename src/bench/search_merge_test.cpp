// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "../index/search_result_merge.h"
#include "../model/search_expression.h"
#include <windows.h>
#include <shlwapi.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <limits>

using namespace pulse::index;

namespace {

// Independent full-sort oracle for the shared provider ordering.
SearchResult PreviousMerge(const Query& query, SearchResult local, SearchResult network) {
    SearchResult result;
    result.total = local.total + network.total;
    result.revision = (std::max)(local.revision, network.revision);
    result.error = local.error ? local.error : network.error;
    result.incomplete = local.incomplete || network.incomplete || result.error != ERROR_SUCCESS;
    result.scanning = local.scanning || network.scanning;
    result.hits.reserve(local.hits.size() + network.hits.size());
    for (auto& hit : local.hits) result.hits.push_back(std::move(hit));
    for (auto& hit : network.hits) result.hits.push_back(std::move(hit));
    const CompiledQuery compiled = ParseQuery(query.needle);
    if (query.rank || query.sort != ResultSort::Index) {
        auto compare_name = [](const Hit& a, const Hit& b) {
            return StrCmpLogicalW(a.name.c_str(), b.name.c_str());
        };
        std::stable_sort(result.hits.begin(), result.hits.end(), [&](const Hit& a, const Hit& b) {
            if (query.rank) {
                const int as = RankName(a.name.data(), static_cast<uint32_t>(a.name.size()), a.is_dir, compiled);
                const int bs = RankName(b.name.data(), static_cast<uint32_t>(b.name.size()), b.is_dir, compiled);
                if (as != bs) return as > bs;
                return false;
            }
            if ((query.sort == ResultSort::Size || query.sort == ResultSort::Mtime) && a.is_dir != b.is_dir)
                return a.is_dir;
            int cmp = 0;
            if (query.sort == ResultSort::Size && a.size != b.size) cmp = a.size < b.size ? -1 : 1;
            else if (query.sort == ResultSort::Mtime && a.mtime != b.mtime) cmp = a.mtime < b.mtime ? -1 : 1;
            else cmp = compare_name(a, b);
            if (query.sort_desc) cmp = -cmp;
            return cmp < 0;
        });
    }
    const size_t begin = (std::min)(query.offset, result.hits.size());
    const size_t end = (std::min)(result.hits.size(), begin + query.limit);
    if (begin) result.hits.erase(result.hits.begin(), result.hits.begin() + begin);
    if (result.hits.size() > end - begin) result.hits.resize(end - begin);
    return result;
}

bool Same(const SearchResult& a, const SearchResult& b) {
    if (a.total != b.total || a.revision != b.revision || a.incomplete != b.incomplete ||
        a.scanning != b.scanning || a.error != b.error || a.hits.size() != b.hits.size()) return false;
    for (size_t i = 0; i < a.hits.size(); ++i) {
        const Hit& x = a.hits[i];
        const Hit& y = b.hits[i];
        if (x.path != y.path || x.name != y.name || x.is_dir != y.is_dir ||
            x.size != y.size || x.mtime != y.mtime) return false;
    }
    return true;
}

SearchResult Fixture(size_t count, uint32_t seed) {
    SearchResult result;
    result.total = count + 123;
    result.revision = seed;
    result.incomplete = true;
    result.error = ERROR_ACCESS_DENIED;
    constexpr std::array<const wchar_t*, 8> names{
        L"report", L"Report", L"report.txt", L"other-report.doc", L"报告", L"文档", L"É", L""};
    for (size_t i = 0; i < count; ++i) {
        seed = seed * 1664525u + 1013904223u;
        const std::wstring name = names[(seed >> 16) % names.size()];
        std::wstring path = i % 5 ? L"C:\\fixture\\" : L"\\\\server\\share\\";
        if (i % 7 == 0) path += std::wstring(300, L'x') + L"\\";
        path += name;
        // Case-insensitive equal keys retain distinct payloads, exposing tie-order changes.
        result.hits.push_back({path, name, (seed & 1u) != 0,
                               (seed >> 8) % 4u, (seed >> 12) % 3u});
    }
    return result;
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--benchmark") {
        const auto local = Fixture(10000, 11);
        const auto network = Fixture(10000, 29);
        for (const wchar_t* needle : {L"report", L"wd"}) {
            for (bool rank : {false, true}) {
                Query query;
                query.needle = needle;
                query.rank = rank;
                query.limit = 48;
                size_t returned = 0;
                MergeSearchResults(query, local, network);
                std::array<double, 7> samples{};
                for (auto& sample : samples) {
                    const auto start = std::chrono::steady_clock::now();
                    returned += MergeSearchResults(query, local, network).hits.size();
                    sample = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - start).count();
                }
                std::sort(samples.begin(), samples.end());
                std::printf("needle=%ls rank=%d candidates=20000 median_ms=%.3f returned=%zu\n",
                    needle, rank, samples[samples.size() / 2], returned);
            }
        }
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--quality-only") {
        Query query; query.limit = 10;
        SearchResult local;
        local.total = 1; local.revision = 7;
        local.hits.push_back({L"C:\\fixture\\local.txt", L"local.txt", false, 0, 0});
        SearchResult network; network.error = ERROR_TIMEOUT; network.incomplete = true;
        const auto failed = MergeSearchResults(query, local, network);
        const bool failed_ok = failed.hits.size() == 1 && failed.total == 1 && failed.revision == 7 &&
            failed.error == ERROR_TIMEOUT && failed.incomplete;
        network = {}; network.revision = 8;
        const auto recovered = MergeSearchResults(query, local, network);
        const bool recovered_ok = recovered.hits.size() == 1 && recovered.revision == 8 &&
            !recovered.error && !recovered.incomplete;
        std::printf("[%s] failed network retains local rows and quality; recovery clears quality\n",
            failed_ok && recovered_ok ? "PASS" : "FAIL");
        return failed_ok && recovered_ok ? 0 : 1;
    }
    int failures = 0;
    size_t cases = 0;
    auto check = [&](bool passed, const char* name) {
        std::printf("[%s] %s\n", passed ? "PASS" : "FAIL", name);
        if (!passed) ++failures;
    };
    // Pair page cuts with the input sizes that make them distinct.
    struct Page { size_t count, offset, limit; };
    constexpr Page pages[] = {
        {0, 0, 1}, {1, 0, 1}, {2, 1, 1}, {31, 0, 32}, {32, 0, 32}, {33, 0, 32},
        {33, 31, 2}, {33, 32, 31}, {33, 33, 1}, {33, 34, 1}, {257, 0, 999},
        {257, 1, 0}, {257, 2, 31}, {257, 31, 1}, {257, 127, 32},
    };
    for (const auto& [count, offset, limit] : pages) {
        const auto local = Fixture(count / 2, 11);
        const auto network = Fixture(count - count / 2, 29);
        const auto local_before = local;
        const auto network_before = network;
        const auto* local_storage = local.hits.data();
        const auto* network_storage = network.hits.data();
        Query page;
        page.offset = offset;
        page.limit = limit;
        const auto compare = [&] {
            ++cases;
            const auto expected = PreviousMerge(page, local_before, network_before);
            if (!Same(MergeSearchResults(page, local, network), expected)) {
                std::printf("[FAIL] merge case %zu count=%zu offset=%zu limit=%zu rank=%d sort=%u desc=%d\n",
                    cases, count, offset, limit, page.rank, static_cast<unsigned>(page.sort), page.sort_desc);
                ++failures;
            }
        };
        for (const wchar_t* needle : {L"", L"report", L"报告", L"wd", L"r*?", L"report | wd !other"}) {
            page.needle = needle;
            compare();
        }
        page.needle = L"report";
        page.sort = ResultSort::Size;
        page.sort_desc = true;
        compare(); // Ranking takes precedence over an explicit sort and direction.
        page.rank = false;
        for (auto sort : {ResultSort::Index, ResultSort::Name, ResultSort::Size, ResultSort::Mtime}) {
            page.sort = sort;
            for (bool desc : {false, true}) {
                page.sort_desc = desc;
                compare();
            }
        }
        if (!Same(local, local_before) || !Same(network, network_before) ||
            local.hits.data() != local_storage || network.hits.data() != network_storage) {
            std::printf("[FAIL] provider inputs mutated count=%zu offset=%zu limit=%zu\n", count, offset, limit);
            ++failures;
        }
    }
    if (!failures) std::puts("[PASS] merged pages match full sorting without mutating provider snapshots");
    Query query;
    query.needle = L"report";
    query.limit = 128;
    auto local = Fixture(43, 8);
    const auto network = Fixture(37, 19);
    const auto network_before = network;
    const auto previous = MergeSearchResults(query, local, network);
    local = Fixture(19, 34);
    check(Same(MergeSearchResults(query, local, network), PreviousMerge(query, local, network)) &&
          Same(network, network_before) && !previous.hits.empty(),
          "one provider update reuses the other retained subscription snapshot");
    check(Same(MergeSearchResults(query, local, local), PreviousMerge(query, local, local)),
          "aliasing provider inputs preserve duplicate hits and order");
    const auto owned = MergeSearchResults(query, Fixture(5, 42), Fixture(7, 69));
    check(Same(owned, PreviousMerge(query, Fixture(5, 42), Fixture(7, 69))),
          "returned page owns its strings after temporary inputs are destroyed");
    {
        SearchResult first, second;
        first.total = second.total = 1;
        first.hits.push_back({L"local", L"report"});
        second.hits.push_back({L"network", L"report"});
        const auto score = RankName(L"report", 6, false, ParseQuery(query.needle));
        const SupplementalFilenameHit extra[] = {
            {{L"alias-a", L"report"}, score}, {{L"alias-b", L"report"}, score},
            {{L"alias-c", L"report"}, score + 1}};
        auto page = query;
        page.offset = 1;
        page.limit = 3;
        const auto ranked = MergeSearchResults(page, first, second, extra);
        check(ranked.total == 5 && ranked.hits.size() == 3 && ranked.hits[0].path == L"local" &&
              ranked.hits[1].path == L"network" && ranked.hits[2].path == L"alias-a",
              "supplemental scores and provider tie order survive both ranked page cuts");
        page.rank = false;
        page.sort = ResultSort::Name;
        page.sort_desc = true;
        const auto named = MergeSearchResults(page, first, second, extra);
        check(named.hits.size() == 3 && named.hits[0].path == L"network" &&
              named.hits[1].path == L"alias-a" && named.hits[2].path == L"alias-b",
              "equal descending names preserve local, network and alias order");
    }
    local.scanning = true;
    for (bool rank : {false, true}) {
        query.rank = rank;
        query.offset = 1;
        query.limit = (std::numeric_limits<size_t>::max)();
        auto bounded = query;
        bounded.limit = local.hits.size() + network.hits.size();
        check(Same(MergeSearchResults(query, local, network), PreviousMerge(bounded, local, network)),
              "maximum page limit does not overflow and retains scanning metadata");
        query.offset = (std::numeric_limits<size_t>::max)();
        bounded = query;
        bounded.limit = 0;
        check(Same(MergeSearchResults(query, local, network), PreviousMerge(bounded, local, network)),
              "out-of-range page preserves metadata without returning hits");
        query.offset = 0;
        query.limit = 0;
        check(Same(MergeSearchResults(query, local, network), PreviousMerge(query, local, network)),
              "zero-sized page preserves scanning and error metadata");
    }
    std::printf("Compared %zu query/page combinations; %d failures\n", cases, failures);
    return failures ? 1 : 0;
}

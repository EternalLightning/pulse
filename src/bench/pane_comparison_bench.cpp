// SPDX-License-Identifier: Apache-2.0
// Run one method per process so the Windows peak counters are independent.
#include "../app/pane_difference_selection.h"
#include "../fs/pane_comparison.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <future>
#include <map>
#include <numeric>
#include <psapi.h>

namespace {
using namespace pulse;
using D = fs::PaneDifference;
using Snapshots = std::array<fs::SnapshotPtr, 2>;
using Clock = std::chrono::steady_clock;

double Milliseconds(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

size_t Id(size_t i, size_t side, size_t count) {
    return ((side ? count - 1 - i : i) * (side ? 7919 : 65537)) % count;
}

D Expected(size_t id, size_t side) {
    switch (id % 20) {
    case 0: return side ? D::Older : D::Newer;
    case 1: return D::Size;
    case 2: return D::BothFolders;
    case 3: return D::Type;
    case 4: return side ? D::RightOnly : D::LeftOnly;
    case 5: return D::Unverified;
    case 6: case 7: return D::Ambiguous;
    case 8: return side ? D::Newer : D::Older;
    default: return D::Match;
    }
}

fs::SnapshotPtr Fixture(size_t count, size_t side) {
    auto rows = std::make_shared<std::vector<fs::DirEntry>>(count);
    for (size_t i = 0; i < count; ++i) {
        auto& row = (*rows)[i];
        const size_t id = Id(i, side, count);
        const size_t kind = id % 20;
        row.name = (id / 20) % 2 ? L"keep-" : L"skip-";
        row.name += kind == 4 ? (side ? L"right-" : L"left-") :
            (side || kind == 7 ? L"数据-É-" : L"数据-é-");
        row.name += std::to_wstring(kind == 7 ? id - 1 : id);
        row.name += kind == 7 ? L".TXT" : L".txt";
        row.is_dir = kind == 2 || (kind == 3 && side == 1);
        row.is_reparse = kind == 5 && side == 0;
        row.mtime.dwLowDateTime = (kind == 0 && !side) || (kind == 8 && side);
        row.size = kind == 1 && side;
        if (id % 37 == 0) row.attrs = FILE_ATTRIBUTE_HIDDEN;
    }
    return rows;
}

struct Pair {
    std::array<size_t, 2> index{SIZE_MAX, SIZE_MAX};
    bool ambiguous = false;

    void Add(size_t side, size_t i) {
        if (index[side] != SIZE_MAX) ambiguous = true;
        index[side] = i;
    }
};

int Order(std::wstring_view a, std::wstring_view b) {
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE);
}

struct Less {
    bool operator()(std::wstring_view a, std::wstring_view b) const { return Order(a, b) == CSTR_LESS_THAN; }
};

void Record(const Snapshots& snapshots, const Pair& pair, fs::PaneComparison& result) {
    if (pair.ambiguous) {
        ++result.unverified;
        return;
    }
    const auto [i, j] = pair.index;
    D value;
    if (i == SIZE_MAX || j == SIZE_MAX) {
        value = i == SIZE_MAX ? D::RightOnly : D::LeftOnly;
    } else {
        const auto& a = (*snapshots[0])[i];
        const auto& b = (*snapshots[1])[j];
        if (a.is_dir != b.is_dir) value = D::Type;
        else if (a.is_reparse || b.is_reparse || ((a.attrs | b.attrs) & FILE_ATTRIBUTE_REPARSE_POINT))
            value = D::Unverified;
        else if (a.is_dir) value = D::BothFolders;
        else if (a.size != b.size) value = D::Size;
        else {
            const auto order = CompareFileTime(&a.mtime, &b.mtime);
            value = order > 0 ? D::Newer : order < 0 ? D::Older : D::Match;
        }
    }
    if (i != SIZE_MAX) result.sides[0].rows[i] = value;
    if (j != SIZE_MAX) result.sides[1].rows[j] = value == D::Newer ? D::Older : value == D::Older ? D::Newer : value;
    if (fs::IsDifference(value)) ++result.differences;
    if (fs::IsUnverified(value)) ++result.unverified;
}

fs::PaneComparison Baseline(const Snapshots& snapshots, bool merge, const std::atomic_bool& cancelled) {
    fs::PaneComparison result;
    for (size_t side = 0; side < 2; ++side) result.sides[side].rows.resize(snapshots[side]->size(), D::Ambiguous);
    if (!merge) {
        std::map<std::wstring_view, Pair, Less> pairs;
        for (size_t side = 0; side < 2; ++side) {
            const auto& rows = *snapshots[side];
            for (size_t i = 0; i < rows.size(); ++i) {
                if (cancelled.load()) return {};
                pairs[rows[i].name].Add(side, i);
            }
        }
        for (const auto& entry : pairs) {
            if (cancelled.load()) return {};
            Record(snapshots, entry.second, result);
        }
        return result;
    }
    std::array<std::vector<size_t>, 2> indices;
    for (size_t side = 0; side < 2; ++side) {
        const auto& rows = *snapshots[side];
        auto& ids = indices[side];
        ids.resize(rows.size());
        std::iota(ids.begin(), ids.end(), size_t{0});
        std::sort(ids.begin(), ids.end(), [&](size_t i, size_t j) { return Less{}(rows[i].name, rows[j].name); });
    }
    std::array<size_t, 2> cursor{};
    const auto more = [&](size_t side) { return cursor[side] < indices[side].size(); };
    const auto name = [&](size_t side) -> std::wstring_view {
        return (*snapshots[side])[indices[side][cursor[side]]].name;
    };
    while (more(0) || more(1)) {
        if (cancelled.load()) return {};
        const auto key = !more(1) || (more(0) && Less{}(name(0), name(1))) ? name(0) : name(1);
        Pair pair;
        for (size_t side = 0; side < 2; ++side)
            while (more(side) && Order(name(side), key) == CSTR_EQUAL)
                pair.Add(side, indices[side][cursor[side]++]);
        Record(snapshots, pair, result);
    }
    return result;
}

bool Match(const char* method, size_t count) {
    const Snapshots snapshots{Fixture(count, 0), Fixture(count, 1)};
    const std::atomic_bool cancelled = false;
    PROCESS_MEMORY_COUNTERS before{}, after{};
    if (!K32GetProcessMemoryInfo(GetCurrentProcess(), &before, sizeof(before))) return false;
    const auto start = Clock::now();
    const auto result = std::string_view(method) == "hash" ? fs::ComparePaneSnapshots(snapshots, {}, false, cancelled)
        : Baseline(snapshots, std::string_view(method) == "merge", cancelled);
    const auto elapsed = Milliseconds(start);
    if (!K32GetProcessMemoryInfo(GetCurrentProcess(), &after, sizeof(after))) return false;
    bool ok = result.differences == count / 20 * 6 && result.unverified == count / 20 * 2;
    for (size_t side = 0; side < 2; ++side) {
        const auto& rows = result.sides[side].rows;
        ok &= rows.size() == count;
        for (size_t i = 0; i < rows.size(); ++i) ok &= rows[i] == Expected(Id(i, side, count), side);
    }
    constexpr double mib = 1024.0 * 1024.0;
    std::printf("[%s] method=%s rows_per_side=%zu ms=%.3f peak_ws_MiB=%.2f peak_commit_MiB=%.2f "
        "peak_commit_growth_MiB=%.2f differences=%zu unverified=%zu\n", ok ? "PASS" : "FAIL", method, count,
        elapsed, after.PeakWorkingSetSize / mib, after.PeakPagefileUsage / mib,
        (after.PeakPagefileUsage - before.PeakPagefileUsage) / mib, result.differences, result.unverified);
    return ok;
}

bool Select(size_t count) {
    app::PlacesCatalog places;
    app::Tab tab;
    tab.group_mode = ui::GroupMode::None;
    tab.current_path = L"C:\\fixture";
    tab.show_hidden_files = false;
    tab.SetSnapshot(Fixture(count, 0));
    auto differences = std::make_shared<fs::PaneDifferences>();
    for (size_t i = 0; i < count; ++i) differences->rows.push_back(Expected(Id(i, 0, count), 0));
    tab.comparison = differences;
    for (bool filtered : {false, true}) {
        tab.filter_text = filtered ? L"keep" : L"";
        tab.differences_only = filtered;
        app::SyncPaneProjection(tab, &places, {}, true);
        const auto start = Clock::now();
        std::vector<int> matches;
        app::CollectFilterMatches(tab, &places, matches);
        std::erase_if(matches, [&](int i) { return !fs::IsDifference(differences->rows[i]); });
        tab.SelectIndices(matches);
        const double baseline = Milliseconds(start);
        const auto expected = tab.SelectedIndices();
        const int focus = tab.selected_index;
        tab.ClearSelection();

        const auto begin = Clock::now();
        auto job = app::PrepareDifferenceSelection(tab, places);
        auto worker = std::async(std::launch::async, [job] { job->Build(); });
        const double prepare = Milliseconds(begin);
        worker.get();
        const auto apply = Clock::now();
        const bool applied = job->Apply(tab, places);
        const double commit = Milliseconds(apply);
        const double total = Milliseconds(begin);
        const auto actual = tab.SelectedIndices();
        const bool ok = applied && !expected.empty() && actual == expected && tab.selected_index == focus &&
            tab.selection_anchor == focus && std::all_of(actual.begin(), actual.end(), [&](int i) {
                const auto& row = (*tab.snapshot)[i];
                return fs::IsDifference(Expected(Id(i, 0, count), 0)) && !(row.attrs & FILE_ATTRIBUTE_HIDDEN) &&
                    (!filtered || row.name.starts_with(L"keep-"));
            });
        std::printf("[%s] method=select rows=%zu filtered=%d selected=%zu before_ui_ms=%.3f "
            "after_ui_ms=%.3f prepare_ms=%.3f apply_ms=%.3f total_ms=%.3f\n", ok ? "PASS" : "FAIL",
            count, filtered, actual.size(), baseline, prepare + commit, prepare, commit, total);
        if (!ok) return false;
        tab.ClearSelection();
    }
    return true;
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    const std::string_view mode = argv[1];
    const std::string_view n = argv[2];
    const size_t count = n == "100000" ? 100000 : n == "1000000" ? 1000000 : 0;
    if (!count) return 2;
    if (mode == "select") return Select(count) ? 0 : 1;
    if (mode != "tree" && mode != "merge" && mode != "hash") return 2;
    return Match(argv[1], count) ? 0 : 1;
}

// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "../app/duplicate_scan.h"

#include <psapi.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <thread>

namespace {
namespace fs = std::filesystem;
using pulse::app::DuplicateScanSession;
using pulse::index::ContentHit;
using pulse::index::ContentSearchMode;
using pulse::index::ContentSearchPhase;
using pulse::index::ContentSearchProgress;
using pulse::index::ContentSearchRequest;
using Clock = std::chrono::steady_clock;
constexpr std::wstring_view scenarios[]{L"distinct", L"large", L"pairs"};
constexpr size_t file_bytes = 4096;

void Require(bool ok, const char* reason) {
    if (!ok) throw std::runtime_error(reason);
}

double Elapsed(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

size_t Key(std::wstring_view scenario, size_t i) {
    return scenario == L"large" ? 0 : scenario == L"pairs" ? i / 2 : i;
}

void Prepare(const fs::path& root, size_t count) {
    fs::create_directories(root.parent_path());
    Require(fs::create_directory(root), "fixture already exists");
    std::array<char, file_bytes> data{};
    for (auto scenario : scenarios) {
        auto dir = root / scenario;
        fs::create_directory(dir);
        for (size_t i = 0; i < count; ++i) {
            const size_t key = Key(scenario, i);
            std::memcpy(data.data(), &key, sizeof(key));
            std::ofstream out(dir / std::to_wstring(i), std::ios::binary);
            out.write(data.data(), data.size());
            out.close();
            Require(out.good(), "fixture write failed");
        }
    }
    std::ofstream marker(root / L"duplicate-perf-v1");
    marker << count;
    marker.close();
    Require(marker.good(), "fixture marker write failed");
}

void CheckDirectory(const fs::path& dir) {
    const DWORD attrs = GetFileAttributesW(dir.c_str());
    Require(attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) &&
        !(attrs & FILE_ATTRIBUTE_REPARSE_POINT), "missing or redirected fixture directory");
}

struct Update {
    ContentSearchProgress state;
    std::vector<ContentHit> hits;
};

void VerifyAndRemove(DuplicateScanSession& model, std::wstring_view scenario, size_t count, double& remove_ms) {
    Require(model.completed && model.CanRecycle() && !model.truncated && model.scanned_files == count,
            "incomplete result");
    const size_t expected = scenario == L"large" ? 1 : scenario == L"pairs" ? count / 2 : 0;
    Require(model.groups.size() == expected, "group count");
    std::vector<bool> seen(count);
    std::vector<std::wstring> removed;
    std::unordered_map<uint32_t, std::wstring> kept;
    std::unordered_set<std::wstring> failed;
    for (size_t g = 0; g < model.groups.size(); ++g) {
        const auto& group = model.groups[g];
        Require(group.files.size() == count / expected && group.keep_index == 0, "group size or default keeper");
        const size_t key = Key(scenario, std::stoull(group.files.front().name));
        model.SetKeep(g, group.files.size() - 1);
        kept[group.id] = group.files.back().path;
        for (size_t i = 0; i < group.files.size(); ++i) {
            const auto& file = group.files[i];
            const auto ordinal = std::stoull(file.name);
            Require(ordinal < count && !seen[ordinal] && Key(scenario, ordinal) == key &&
                file.size == file_bytes && file.proof && file.proof->sha256 == group.files.front().proof->sha256,
                "group membership or proof");
            seen[ordinal] = true;
            if (i == group.keep_index) continue;
            if ((g + i) % 7 == 0) failed.insert(file.path);
            else removed.push_back(file.path);
        }
    }
    const auto start = Clock::now();
    model.RemoveDeleted(removed);
    remove_ms = Elapsed(start);
    Require(model.ExtraCount() == failed.size(), "partial result count");
    for (const auto& group : model.groups) {
        Require(group.keep_index < group.files.size() && kept.at(group.id) == group.files[group.keep_index].path,
            "keeper changed after partial removal");
        for (size_t i = 0; i < group.files.size(); ++i)
            if (i != group.keep_index) Require(failed.erase(group.files[i].path) == 1, "wrong remaining file");
    }
    Require(failed.empty(), "failed row disappeared");
}

double CancelLatency(const ContentSearchRequest& request) {
    std::atomic<bool> cancel{false};
    std::thread trigger;
    Clock::time_point requested;
    ContentSearchProgress last;
    bool visible = false;
    const bool ok = RunContentSearch(request, cancel, [&](const auto& state, auto hits) {
        if (state.phase == ContentSearchPhase::Hashing && !trigger.joinable()) {
            trigger = std::thread([&] {
                std::this_thread::sleep_for(std::chrono::milliseconds(3));
                requested = Clock::now();
                cancel = true;
            });
        }
        last = state;
        visible |= !hits.empty();
        return true;
    });
    const auto end = Clock::now();
    if (trigger.joinable()) trigger.join();
    Require(!ok && last.done && last.error == ERROR_CANCELLED && !visible, "cancellation did not interrupt hashing");
    return std::chrono::duration<double, std::milli>(end - requested).count();
}

double ReplaySplit(const std::vector<Update>& updates) {
    DuplicateScanSession model;
    std::wstring keeper;
    const auto start = Clock::now();
    for (const auto& update : updates) {
        model.generation = update.state.generation;
        for (size_t i = 0; i < update.hits.size(); i += 64) {
            const auto end = std::min(i + 64, update.hits.size());
            model.ApplyUpdate(update.state, {update.hits.begin() + i, update.hits.begin() + end});
            if (keeper.empty()) {
                model.SetKeep(0, 1);
                keeper = model.groups.at(0).files.at(1).path;
            }
        }
        if (update.hits.empty()) model.ApplyUpdate(update.state, {});
    }
    const auto duration = Elapsed(start);
    Require(model.completed && model.groups.size() == 1 &&
        model.groups[0].files.at(model.groups[0].keep_index).path == keeper, "cross-batch keeper changed");
    return duration;
}

void Run(const fs::path& root, std::wstring_view scenario, size_t count, int repeats) {
    ContentSearchRequest request;
    request.mode = ContentSearchMode::Duplicates;
    request.generation = 1;
    request.root = (root / scenario).wstring();
    request.maximum_hits = 10000;
    std::printf("scenario,count,trial,scan_ms,files_per_s,read_bytes,apply_ms,max_apply_ms,remove_ms,split64_ms,cancel_ms,peak_ws_kib,peak_commit_kib\n");
    for (int i = 0; i <= repeats; ++i) {
        std::vector<Update> updates;
        double scan_ms = 0;
        bool ok = false;
        // Capture real delivery boundaries, then replay on the calling thread
        // without including model time in the worker scan measurement.
        std::thread worker([&] {
            std::atomic<bool> cancel{false};
            const auto start = Clock::now();
            ok = RunContentSearch(request, cancel, [&](const auto& state, auto hits) {
                updates.push_back({state, std::move(hits)});
                return true;
            });
            scan_ms = Elapsed(start);
        });
        worker.join();
        Require(ok, "scan failed");
        DuplicateScanSession model;
        model.generation = request.generation;
        model.scanning = true;
        double apply_ms = 0, maximum = 0, remove_ms = 0;
        for (const auto& update : updates) {
            const auto start = Clock::now();
            model.ApplyUpdate(update.state, update.hits);
            const auto ms = Elapsed(start);
            apply_ms += ms;
            maximum = (std::max)(maximum, ms);
        }
        VerifyAndRemove(model, scenario, count, remove_ms);
        const double split = scenario == L"large" ? ReplaySplit(updates) : 0;
        const auto latency = CancelLatency(request);
        PROCESS_MEMORY_COUNTERS memory{};
        Require(GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof(memory)) != FALSE, "memory measurement failed");
        if (i) std::printf("%ls,%zu,%d,%.4f,%.2f,%llu,%.4f,%.4f,%.4f,%.4f,%.4f,%zu,%zu\n",
            scenario.data(), count, i, scan_ms, 1000.0 * count / scan_ms, model.scanned_bytes, apply_ms, maximum,
            remove_ms, split, latency, memory.PeakWorkingSetSize / 1024, memory.PeakPagefileUsage / 1024);
    }
}
} // namespace

int wmain(int argc, wchar_t** argv) try {
    Require(argc >= 3, "usage: --prepare ID COUNT | --run ID distinct|large|pairs REPEATS | --cleanup ID");
    const std::wstring mode = argv[1], id = argv[2];
    Require(!id.empty() && id.size() <= 48 && id.find_first_not_of(
        L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == std::wstring::npos, "invalid fixture ID");
    const auto root = fs::current_path() / L"bench_data" / L"phase2" / (L"duplicate-" + id);
    size_t count = 0;
    if (mode == L"--prepare" && argc == 4) count = std::stoull(argv[3]);
    else {
        CheckDirectory(root);
        std::ifstream(root / L"duplicate-perf-v1") >> count;
    }
    Require(count >= 2000 && count <= 10000 && !(count % 2), "expected an even file count in [2000,10000]");
    if (mode == L"--prepare" && argc == 4) Prepare(root, count);
    else if (mode == L"--cleanup" && argc == 3) {
        for (auto scenario : scenarios) {
            auto dir = root / scenario;
            CheckDirectory(dir);
            for (size_t i = 0; i < count; ++i) fs::remove(dir / std::to_wstring(i));
            fs::remove(dir);
        }
        fs::remove(root / L"duplicate-perf-v1");
        fs::remove(root);
    } else {
        Require(mode == L"--run" && argc == 5 &&
            std::find(std::begin(scenarios), std::end(scenarios), argv[3]) != std::end(scenarios), "invalid arguments");
        CheckDirectory(root / argv[3]);
        const int repeats = std::stoi(argv[4]);
        Require(repeats > 0 && repeats <= 100, "invalid repeats");
        Run(root, argv[3], count, repeats);
    }
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "[FAIL] %s\n", e.what());
    return 1;
}

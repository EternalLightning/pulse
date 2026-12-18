// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "../index/network_index.h"
#include "../index/search_result_merge.h"
#include "../common/localization.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <cstdio>
#include <latch>
#include <winnetwk.h>

namespace pulse::index::testing {
struct NetworkIndexAccess {
    static void Seed(NetworkIndex& index, const std::wstring& path) {
        index.running_ = true;
        NetworkIndex::RootState root;
        root.info.path = path;
        index.roots_.push_back(std::move(root));
    }
    static bool LoadConfiguration(NetworkIndex& index) {
        std::vector<std::wstring> configured;
        return index.LoadConfiguration(configured);
    }
    static void Build(NetworkIndex& index, const std::wstring& path) {
        auto& root = index.roots_[0];
        root.full_requested = false;
        root.full_due = NetworkIndex::Clock::time_point::max();
        index.BuildRoot(path, index.generation_);
    }
    static const void* Shard(const NetworkIndex& index) { return index.roots_[0].shard.get(); }
    static void Unavailable(NetworkIndex& index, const std::wstring& path, bool building = false) {
        std::lock_guard lock(index.mu_);
        NetworkIndex::RootState root;
        root.info.path = path; root.info.building = building;
        root.full_requested = false;
        index.roots_.push_back(std::move(root));
    }
    static void Quality(NetworkIndex& index, bool online, bool building, bool failed) {
        std::lock_guard lock(index.mu_);
        auto& info = index.roots_[0].info;
        info.online = online; info.building = building;
        info.error = failed ? L"injected synchronization failure" : L"";
    }
    static bool StartWatching(NetworkIndex& index, const std::wstring& first, const std::wstring& second) {
        Seed(index, first);
        Seed(index, second);
        for (auto& root : index.roots_) root.info.online = true;
        index.watch_wake_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!index.watch_wake_event_) return false;
        index.watch_thread_ = std::thread([&index] { index.WatchLoop(); });
        return true;
    }
    static bool WakeWatch(NetworkIndex& index) { return SetEvent(index.watch_wake_event_) != FALSE; }
    static bool StopSynchronizesWithSearchWait() {
        NetworkIndex index;
        index.running_ = true;
        index.have_pending_search_ = true;
        std::unique_lock lock(index.mu_);
        std::latch started(1);
        std::thread stopper([&] {
            started.count_down();
            index.Stop();
        });
        started.wait();
        const auto while_locked = WaitForSingleObject(stopper.native_handle(), 200);
        lock.unlock();
        stopper.join();
        return while_locked == WAIT_TIMEOUT && !index.running_ && !index.have_pending_search_;
    }
    static void ClearRequestedScans(NetworkIndex& index) {
        std::lock_guard lock(index.mu_);
        for (auto& root : index.roots_) {
            root.full_requested = false;
            root.full_due = NetworkIndex::Clock::time_point::max();
        }
    }
    static size_t ChangedRoots(NetworkIndex& index) {
        std::lock_guard lock(index.mu_);
        return std::count_if(index.roots_.begin(), index.roots_.end(),
            [](const auto& root) { return !root.changed_paths.empty(); });
    }
    static void Queue(NetworkIndex& index, const std::wstring& root,
                      std::initializer_list<NetworkIndex::ChangedPaths::value_type> paths, bool gap = false) {
        index.QueueWatchChanges(root, NetworkIndex::ChangedPaths(paths), gap, true);
    }
    static auto Pending(NetworkIndex& index) {
        std::lock_guard lock(index.mu_);
        const auto& root = index.roots_[0];
        return std::tuple(root.changed_paths.size(), root.batch_due, root.full_due, root.full_requested);
    }
    static auto RetryDelay(NetworkIndex& index) { return index.roots_[0].retry_delay; }
    static void StartCrawling(NetworkIndex& index) {
        index.crawl_thread_ = std::thread([&index] { index.CrawlLoop(); });
    }
    static bool WaitForUpdate(NetworkIndex& index, const void* previous) {
        const ULONGLONG deadline = GetTickCount64() + 3000;
        do {
            {
                std::lock_guard lock(index.mu_);
                const auto& root = index.roots_[0];
                if (!root.info.building && root.shard.get() != previous && root.info.error.empty()) return true;
            }
            Sleep(5);
        } while (GetTickCount64() < deadline);
        return false;
    }
    static SearchResult Search(NetworkIndex& index, const std::wstring& prefix) {
        Query query; query.path_prefix = prefix; query.limit = 100;
        return Search(index, query);
    }
    static SearchResult Search(NetworkIndex& index, const Query& query) {
        if (!index.search_thread_.joinable())
            index.search_thread_ = std::thread([&] { index.SearchLoop(); });
        static uint32_t id = 100;
        index.SearchAsync(query, ++id);
        SearchResult result;
        for (unsigned retry = 0; retry < 1000; ++retry) {
            if (index.TakeResult(id, result)) return result;
            Sleep(1);
        }
        result.error = ERROR_TIMEOUT; result.incomplete = true;
        return result;
    }
};
}

namespace {
using namespace pulse::index;
enum class Scan { Ordering, Complete, ChildDenied, NextFailed, EmptyRoot, EmptyChild, MissingChild, RootDenied };
Scan scan = Scan::Complete;
unsigned root_next = 0;
unsigned universal_calls = 0;
int failures = 0;
HANDLE watches_armed = nullptr;
std::atomic<bool> first_watch_wait{true};
std::atomic<DWORD> simultaneous_watch_result{WAIT_FAILED};

void Check(bool ok, const wchar_t* name) {
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, name, -1, nullptr, 0, nullptr, nullptr);
    std::string label(static_cast<size_t>(std::max(1, bytes)), '\0');
    if (bytes > 0) WideCharToMultiByte(CP_UTF8, 0, name, -1, label.data(), bytes, nullptr, nullptr);
    std::fprintf(stdout, "[%s] %s\n", ok ? "PASS" : "FAIL", label.c_str());
    std::fflush(stdout);
    if (!ok) ++failures;
}

void Fill(WIN32_FIND_DATAW* find, const wchar_t* name, bool directory = false) {
    *find = {};
    wcscpy_s(find->cFileName, name);
    find->dwFileAttributes = directory ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
}

HANDLE WINAPI First(LPCWSTR pattern, FINDEX_INFO_LEVELS, LPVOID data,
                    FINDEX_SEARCH_OPS, LPVOID, DWORD) {
    auto* find = static_cast<WIN32_FIND_DATAW*>(data);
    const bool child = std::wstring(pattern).find(L"\\child\\*") != std::wstring::npos;
    if (scan == Scan::Ordering) {
        if (std::wstring(pattern).find(L"\\item2\\*") != std::wstring::npos) {
            SetLastError(ERROR_FILE_NOT_FOUND); return INVALID_HANDLE_VALUE;
        }
        root_next = 0; Fill(find, L"item10"); find->nFileSizeLow = 1;
        return reinterpret_cast<HANDLE>(static_cast<uintptr_t>(1));
    }
    if ((!child && (scan == Scan::EmptyRoot || scan == Scan::RootDenied)) ||
        (child && (scan == Scan::ChildDenied || scan == Scan::EmptyChild || scan == Scan::MissingChild))) {
        SetLastError(scan == Scan::EmptyRoot || scan == Scan::EmptyChild ? ERROR_FILE_NOT_FOUND :
                     scan == Scan::MissingChild ? ERROR_PATH_NOT_FOUND : ERROR_ACCESS_DENIED);
        return INVALID_HANDLE_VALUE;
    }
    if (!child) root_next = 0;
    Fill(find, child ? L"child.txt" : L"kept.txt");
    return reinterpret_cast<HANDLE>(static_cast<uintptr_t>(child ? 2 : 1));
}

BOOL WINAPI Next(HANDLE handle, LPWIN32_FIND_DATAW find) {
    if (scan == Scan::Ordering) {
        if (root_next < 2) {
            const bool directory = root_next++ == 0;
            Fill(find, directory ? L"item2" : L"item1", directory);
            find->nFileSizeLow = directory ? 100 : 2;
            find->ftLastWriteTime.dwLowDateTime = directory ? 100 : 2;
            return TRUE;
        }
        SetLastError(ERROR_NO_MORE_FILES); return FALSE;
    }
    if (handle == reinterpret_cast<HANDLE>(static_cast<uintptr_t>(1))) {
        if (scan == Scan::NextFailed) {
            SetLastError(ERROR_BAD_NETPATH);
            return FALSE;
        }
        if (root_next++ == 0) {
            Fill(find, L"child", true);
            return TRUE;
        }
    }
    SetLastError(ERROR_NO_MORE_FILES);
    return FALSE;
}

BOOL WINAPI Close(HANDLE) {
    // Ensure the scan captures the enumeration error before closing its handle.
    SetLastError(ERROR_SUCCESS);
    return TRUE;
}

DWORD WINAPI Universal(LPCWSTR, DWORD, LPVOID data, LPDWORD bytes) {
    ++universal_calls;
    const wchar_t* unc = L"\\\\server\\share\\folder";
    const DWORD required = static_cast<DWORD>(sizeof(UNIVERSAL_NAME_INFOW) +
                                             (wcslen(unc) + 1) * sizeof(wchar_t));
    SetLastError(ERROR_SUCCESS);
    if (!data) { *bytes = required; return ERROR_MORE_DATA; }
    if (*bytes < required) return ERROR_INSUFFICIENT_BUFFER;
    auto* info = static_cast<UNIVERSAL_NAME_INFOW*>(data);
    info->lpUniversalName = reinterpret_cast<LPWSTR>(info + 1);
    wcscpy_s(info->lpUniversalName, wcslen(unc) + 1, unc);
    return NO_ERROR;
}

DWORD WINAPI RejectUniversal(LPCWSTR, DWORD, LPVOID, LPDWORD) {
    return ERROR_NOT_CONNECTED;
}

UINT WINAPI SearchDriveType(LPCWSTR root) {
    return root[0] == L'Z' || root[0] == L'X' ? DRIVE_REMOTE : DRIVE_FIXED;
}

DWORD WINAPI SearchUniversal(LPCWSTR path, DWORD, LPVOID data, LPDWORD bytes) {
    if (path[0] != L'Z') return ERROR_NOT_CONNECTED;
    const auto unc = std::wstring(L"\\\\fixture.invalid\\share") + (path + 2);
    const DWORD required = static_cast<DWORD>(sizeof(UNIVERSAL_NAME_INFOW) + (unc.size() + 1) * sizeof(wchar_t));
    if (!data || *bytes < required) { *bytes = required; return ERROR_MORE_DATA; }
    auto* info = static_cast<UNIVERSAL_NAME_INFOW*>(data);
    info->lpUniversalName = reinterpret_cast<LPWSTR>(info + 1);
    wcscpy_s(info->lpUniversalName, unc.size() + 1, unc.c_str());
    return NO_ERROR;
}

std::string Read(const std::wstring& path) {
    std::ifstream stream(std::filesystem::path(path), std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}
}

int RunNetworkWatchRegressionTests() {
    using namespace pulse::index::testing;
    Check(NetworkIndexAccess::StopSynchronizesWithSearchWait(),
        L"shutdown synchronizes with the mutex used to enter the search wait");
    const auto directory = std::filesystem::absolute(std::filesystem::path(L"bench_data")) /
        (L"pulse-network-watch-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
         std::to_wstring(GetTickCount64()));
    const auto first = directory / L"first", second = directory / L"second";
    std::filesystem::create_directories(first);
    std::filesystem::create_directories(second);
    watches_armed = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    NetworkIndexHooks hooks;
    hooks.before_watch_wait = [](const std::vector<HANDLE>& events) {
        if (events.size() != 3 || !first_watch_wait.exchange(false)) return;
        SetEvent(watches_armed);
        simultaneous_watch_result = WaitForMultipleObjects(3, events.data(), TRUE, 3000);
        // Wait-all consumes the auto-reset topology event. Restore it for production's wait.
        if (simultaneous_watch_result == WAIT_OBJECT_0) SetEvent(events.front());
    };
    SetNetworkIndexHooks(&hooks);
    {
        NetworkIndex index;
        const bool started = watches_armed && NetworkIndexAccess::StartWatching(index, first.wstring(), second.wstring());
        Check(started && WaitForSingleObject(watches_armed, 3000) == WAIT_OBJECT_0,
            L"arm both isolated directory watches before mutating the roots");
        if (started) {
            NetworkIndexAccess::ClearRequestedScans(index);
            Check(NetworkIndexAccess::WakeWatch(index) &&
                std::filesystem::create_directory(first / L"new-one") &&
                std::filesystem::create_directory(second / L"new-two"),
                L"signal the configuration wake and mutate both watched directories");
            const ULONGLONG deadline = GetTickCount64() + 4000;
            while (NetworkIndexAccess::ChangedRoots(index) < 2 && GetTickCount64() < deadline) Sleep(5);
            Check(simultaneous_watch_result == WAIT_OBJECT_0,
                L"both real directory completions are ready alongside the configuration wake");
            Check(NetworkIndexAccess::ChangedRoots(index) == 2,
                L"simultaneous directory completions queue both roots for reconciliation");
            const auto roots = index.Roots();
            Check(roots[0].watching && roots[1].watching,
                L"both roots remain watched after their changes are drained");
        }
        index.Stop();
    }
    SetNetworkIndexHooks(nullptr);
    if (watches_armed) CloseHandle(watches_armed);
    std::filesystem::remove_all(directory);
    return failures ? 1 : 0;
}

int RunNetworkIndexRegressionTests() {
    using namespace pulse::index::testing;
    const auto directory = std::filesystem::absolute(std::filesystem::path(L"bench_data")) /
        (L"pulse-network-scan-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
         std::to_wstring(GetTickCount64()));
    if (!std::filesystem::create_directory(directory)) return 1;
    NetworkIndexHooks hooks;
    hooks.find_first = First;
    hooks.find_next = Next;
    hooks.find_close = Close;
    hooks.universal_name = SearchUniversal;
    hooks.drive_type = SearchDriveType;
    hooks.shard_base = (directory / L"shard").wstring();
    SetNetworkIndexHooks(&hooks);
    {
        NetworkIndex index;
        const std::wstring root = L"\\\\fixture.invalid\\share";
        NetworkIndexAccess::Seed(index, root);
        NetworkIndexAccess::Build(index, root);
        const void* original = NetworkIndexAccess::Shard(index);
        auto old_path = hooks.shard_base + L"-0.bin";
        auto original_bytes = Read(old_path);
        Check(original && index.Roots()[0].indexed_items == 3 && !original_bytes.empty(),
              L"complete injected scan publishes three records");
        auto result = NetworkIndexAccess::Search(index, root);
        Check(result.total == 3 && !result.incomplete && !result.error,
              L"healthy root produces a complete query response");
        Query mapped;
        mapped.path_prefix = L"Z:\\";
        mapped.needle = L".txt";
        mapped.limit = 10;
        result = NetworkIndexAccess::Search(index, mapped);
        Check(result.total == 2 && !result.incomplete, L"mapped drive root reuses the indexed share");
        for (const auto* folder : {L"Z:\\child", L"\\\\?\\Z:\\child\\", L"Z:/child"}) {
            mapped.path_prefix = folder;
            result = NetworkIndexAccess::Search(index, mapped);
            Check(result.total == 1 && result.hits.size() == 1 && result.hits[0].path == root + L"\\child\\child.txt",
                  L"mapped subdirectory excludes the root sibling for plain, extended and slash paths");
        }
        for (const auto* folder : {L"Z:\\chil", L"X:\\child", L"C:\\child", L"Z:child", L"\\\\?\\"}) {
            mapped.path_prefix = folder;
            result = NetworkIndexAccess::Search(index, mapped);
            Check(!result.total && !result.incomplete, L"mapping failure, local paths and partial components cannot widen a query");
        }
        NetworkIndexAccess::Unavailable(index, L"\\\\fixture.invalid\\offline");
        result = NetworkIndexAccess::Search(index, L"");
        Check(result.total == 3 && result.incomplete && result.error == ERROR_NETWORK_UNREACHABLE,
              L"global query reports omitted offline coverage while retaining healthy hits");
        result = NetworkIndexAccess::Search(index, root);
        Check(result.total == 3 && !result.incomplete && !result.error,
              L"healthy scoped query ignores unrelated offline root");
        NetworkIndexAccess::Unavailable(index, root + L"2");
        result = NetworkIndexAccess::Search(index, root);
        Check(result.total == 3 && !result.incomplete && !result.error,
              L"scope overlap respects the root path component boundary");
        NetworkIndexAccess::Unavailable(index, L"\\\\fixture.invalid\\building", true);
        result = NetworkIndexAccess::Search(index, L"\\\\fixture.invalid\\building");
        Check(result.total == 0 && result.incomplete && result.error == ERROR_NOT_READY,
              L"first build without a shard reports incomplete coverage instead of complete empty");
        NetworkIndexAccess::Quality(index, true, true, false);
        result = NetworkIndexAccess::Search(index, root);
        Check(result.total == 3 && result.incomplete && result.error == ERROR_NOT_READY,
              L"rebuilding root retains old hits and reports in-progress coverage");
        NetworkIndexAccess::Quality(index, true, false, true);
        result = NetworkIndexAccess::Search(index, root);
        Check(result.total == 3 && result.incomplete && result.error == ERROR_READ_FAULT,
              L"failed synchronization marks retained stale shard results incomplete");
        NetworkIndexAccess::Quality(index, false, false, true);
        result = NetworkIndexAccess::Search(index, root);
        Check(result.total == 0 && result.incomplete && result.error == ERROR_NETWORK_UNREACHABLE,
              L"offline retained shard reports its missing query coverage");
        NetworkIndexAccess::Quality(index, true, false, false);
        result = NetworkIndexAccess::Search(index, root);
        Check(result.total == 3 && !result.incomplete && !result.error,
              L"successful recovery restores complete scoped coverage");
        for (const auto mode : {Scan::ChildDenied, Scan::NextFailed, Scan::MissingChild, Scan::RootDenied}) {
            scan = Scan::Complete;
            NetworkIndexAccess::Build(index, root);
            original = NetworkIndexAccess::Shard(index);
            const bool slot_zero = std::filesystem::exists(hooks.shard_base + L"-0.bin");
            old_path = hooks.shard_base + (slot_zero ? L"-0.bin" : L"-1.bin");
            original_bytes = Read(old_path);
            scan = mode;
            NetworkIndexAccess::Build(index, root);
            const auto info = index.Roots()[0];
            Check(NetworkIndexAccess::Shard(index) == original && info.indexed_items == 3 &&
                  !info.building && info.progress == 0 && !info.error.empty() &&
                  info.online == (mode != Scan::RootDenied) &&
                  (mode == Scan::RootDenied ||
                   info.state == pulse::l10n::Get(pulse::l10n::StringId::NetworkIndexSyncFailedPreserved)) &&
                  Read(old_path) == original_bytes &&
                  !std::filesystem::exists(hooks.shard_base + (slot_zero ? L"-1.bin" : L"-0.bin")),
                  mode == Scan::ChildDenied ? L"child access denied retains old shard and disk bytes" :
                  mode == Scan::NextFailed ? L"FindNext network failure retains old shard and disk bytes" :
                  mode == Scan::MissingChild ? L"disappeared child retains old shard and disk bytes" :
                  L"root access denied retains old shard and disk bytes");
        }
        scan = Scan::EmptyChild;
        NetworkIndexAccess::Build(index, root);
        Check(index.Roots()[0].indexed_items == 2 && index.Roots()[0].progress == 100 &&
              index.Roots()[0].error.empty(), L"empty child is a complete successful scan");
        scan = Scan::EmptyRoot;
        NetworkIndexAccess::Build(index, root);
        Check(index.Roots()[0].indexed_items == 0 && index.Roots()[0].online &&
              index.Roots()[0].progress == 100 && index.Roots()[0].error.empty(),
              L"empty root publishes an online empty shard");
        scan = Scan::Ordering;
        NetworkIndexAccess::Build(index, root);
        bool ordered_pages = true;
        for (const bool rank : {false, true}) {
            Query count;
            count.path_prefix = root;
            count.rank = rank;
            count.sort = ResultSort::Name;
            count.offset = SIZE_MAX;
            count.limit = 0;
            const auto counted = NetworkIndexAccess::Search(index, count);
            Check(counted.total == 3 && counted.hits.empty() && !counted.incomplete,
                L"network count-only requests ignore offset and never materialize a page");
        }
        for (bool rank : {false, true}) for (bool desc : {false, true})
            for (auto sort : {ResultSort::Name, ResultSort::Size, ResultSort::Mtime}) {
                Query query; query.path_prefix = root; query.limit = 100; query.rank = rank;
                query.sort = sort; query.sort_desc = desc;
                const auto all = NetworkIndexAccess::Search(index, query);
                ordered_pages &= all.hits.size() == 3;
                if (!rank && !all.hits.empty()) ordered_pages &= all.hits[0].name ==
                    (sort == ResultSort::Name ? (desc ? L"item10" : L"item1") : L"item2");
                SearchResult local; local.total = 1;
                local.hits.push_back({L"C:\\fixture\\item3", L"item3", false, 3, 3});
                for (size_t offset : {size_t{0}, size_t{1}, size_t{2}}) {
                    auto page = query; page.offset = offset; page.limit = 1;
                    const auto direct = NetworkIndexAccess::Search(index, page);
                    ordered_pages &= direct.total == all.total && direct.hits.size() == 1 &&
                        offset < all.hits.size() && direct.hits.front().path == all.hits[offset].path;
                    auto provider = page; provider.offset = 0; provider.limit += offset;
                    const auto actual = MergeSearchResults(page, local, NetworkIndexAccess::Search(index, provider));
                    const auto expected = MergeSearchResults(page, local, all);
                    ordered_pages &= actual.hits.size() == expected.hits.size() && actual.hits.size() == 1 &&
                        actual.hits[0].path == expected.hits[0].path;
                }
            }
        Check(ordered_pages, L"real network candidate heap and merged pages share natural order, directory priority and stable rank ties");
    }
    hooks.universal_name = Universal;
    Check(NormalizeNetworkRoot(L"Z:\\folder") == L"\\\\server\\share\\folder" &&
          universal_calls == 2, L"mapped path uses WNet status despite unrelated LastError");
    Check(NormalizeNetworkRoot(L"\\\\?\\C:\\fixture").empty(), L"reject extended local device root");
    Check(NormalizeNetworkRoot(L"\\\\.\\C:\\fixture").empty(), L"reject Win32 local device root");
    Check(NormalizeNetworkRoot(L"\\\\?\\UNC\\server\\share\\folder") ==
          L"\\\\server\\share\\folder", L"preserve extended UNC normalization");
    SetNetworkIndexHooks(nullptr);
    std::error_code cleanup;
    std::filesystem::remove_all(directory, cleanup);
    Check(!cleanup && !std::filesystem::exists(directory), L"remove and enumerate isolated network scan fixtures");
    if (cleanup) std::fprintf(stderr, "[FAIL] network scan cleanup: error=%d %s\n",
        cleanup.value(), cleanup.message().c_str());
    return failures ? 1 : 0;
}

int RunNetworkConfigRegressionTests() {
    using namespace pulse::index;
    using namespace pulse::index::testing;
    std::fputs("[DIAG] network-config entered fixture\n", stderr);
    std::fflush(stderr);
    wchar_t executable[32768]{};
    const DWORD length = GetModuleFileNameW(nullptr, executable, ARRAYSIZE(executable));
    if (!length || length >= ARRAYSIZE(executable)) {
        std::fprintf(stderr, "[FAIL] fixture executable path: win32=%lu\n", GetLastError());
        return 1;
    }
    const auto directory = std::filesystem::path(executable).parent_path().parent_path() / L"bench_data" /
        (L"pulse-network-config-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
         std::to_wstring(GetTickCount64()));
    std::error_code directory_error;
    if (!std::filesystem::create_directories(directory, directory_error)) {
        std::fprintf(stderr, "[FAIL] create isolated network-config fixture: error=%d %s\n",
            directory_error.value(), directory_error.message().c_str());
        return 1;
    }
    const auto directory_utf8 = directory.u8string();
    std::fprintf(stderr, "[DIAG] network-config directory=%s\n",
        reinterpret_cast<const char*>(directory_utf8.c_str()));
    std::fflush(stderr);
    const auto path = (directory / L"network-index.json").wstring();
    NetworkIndexHooks hooks;
    hooks.config_path = path;
    hooks.shard_base = (directory / L"shards").wstring();
    hooks.universal_name = RejectUniversal;
    SetNetworkIndexHooks(&hooks);
    struct HookReset {
        ~HookReset() { SetNetworkIndexHooks(nullptr); }
    } reset_hooks;
    const auto write = [&](const std::string& bytes) {
        std::ofstream stream(std::filesystem::path(path), std::ios::binary | std::ios::trunc);
        stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        return stream.good();
    };
    std::vector<std::wstring> roots;
    std::wstring error = L"stale";
    NetworkConfigLoadStatus status = NetworkConfigLoadStatus::Invalid;
    Check(LoadNetworkRootsFile(path, roots, &error, &status) && roots.empty() && error.empty() &&
          status == NetworkConfigLoadStatus::MissingFile, L"absent configuration is distinct from an empty roots array");
    Check(write(R"({"roots":[]})") && LoadNetworkRootsFile(path, roots, &error, &status) &&
          roots.empty() && error.empty() && status == NetworkConfigLoadStatus::Empty,
          L"explicit empty roots loads successfully");
    const std::string unicode = R"({"version":1,"roots":["\\\\server\\share\\\u4E2D\u6587\uD83D\uDE00"]})";
    Check(write(unicode) && LoadNetworkRootsFile(path, roots, &error, &status) &&
          status == NetworkConfigLoadStatus::Loaded && roots.size() == 1 &&
          roots[0] == L"\\\\server\\share\\中文\U0001F600",
          L"Unicode escapes and surrogate pairs decode to the actual UNC path");
    int invalid_case = 0;
    const int before_invalid = failures;
    for (const auto& invalid : std::vector<std::string>{
            R"({"roots":[123]})", R"({"roots":["\\server\share"])",
            R"({"roots":[])", R"({"roots":[] "other":1})", R"({"roots":["x",]})",
            R"({"roots":null})", R"({"roots":[] ,"roots":[]})", R"({"roots":[]} garbage)",
            R"({"roots":["\uD800"]})", R"({"roots":["\q"]})", R"({"roots":["\uZZZZ"]})",
            R"({"roots":["\\server\share\u0000hidden"]})", R"({"roots":["C:\local"]})",
            "", std::string("{\"roots\":[\"") + static_cast<char>(0xFF) + "\"]}"}) {
        ++invalid_case;
        roots = {L"sentinel"};
        const bool written = write(invalid);
        const bool rejected = written && !LoadNetworkRootsFile(path, roots, &error, &status) &&
            roots.empty() && !error.empty() && status == NetworkConfigLoadStatus::Invalid;
        const bool preserved = written && !SaveNetworkRootsFile(path, {L"\\\\server\\new"}, &error) &&
            !error.empty() && Read(path) == invalid;
        if (!rejected || !preserved) {
            std::fprintf(stderr, "[FAIL] malformed config %d written=%d rejected=%d preserved=%d\n",
                invalid_case, written, rejected, preserved);
            ++failures;
        }
    }
    if (failures == before_invalid)
        std::printf("[PASS] rejected %d malformed configurations without publishing roots or overwriting bytes\n", invalid_case);
    Check(write(R"({"version":1})") && !LoadNetworkRootsFile(path, roots, &error, &status) &&
          status == NetworkConfigLoadStatus::MissingRoots && !error.empty(),
          L"missing roots key is reported separately");
    Check(write(R"({"roots":[123]})"), L"write failed-start configuration fixture");
    const auto before = Read(path);
    {
        NetworkIndex index;
        Check(!NetworkIndexAccess::LoadConfiguration(index) && !index.ConfigurationError().empty(),
              L"startup loader retains and exposes configuration failure");
        NetworkIndexAccess::Seed(index, L"\\\\server\\existing");
        Check(!index.AddRoot(L"\\\\server\\new", &error) && !error.empty() &&
              index.Roots().size() == 1 && Read(path) == before,
              L"add after failed load preserves original file and in-memory roots");
        Check(!index.RemoveRoot(L"\\\\server\\existing", &error) && !error.empty() &&
              index.Roots().size() == 1 && Read(path) == before,
              L"remove after failed load preserves original file and in-memory roots");
    }
    Check(write(R"({"roots":[]})"), L"write I/O denial fixture");
    const auto io_before = Read(path);
    HANDLE locked = CreateFileW(path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
    Check(locked != INVALID_HANDLE_VALUE, L"hold isolated configuration with sharing denied");
    Check(!LoadNetworkRootsFile(path, roots, &error, &status) &&
          status == NetworkConfigLoadStatus::IoError && !error.empty(), L"I/O failure is distinct from malformed JSON");
    Check(!SaveNetworkRootsFile(path, {L"\\\\server\\new"}, &error) && !error.empty(),
          L"save refuses configuration that cannot be read");
    if (locked != INVALID_HANDLE_VALUE) CloseHandle(locked);
    Check(Read(path) == io_before, L"I/O failure preserves original file bytes");
    {
        NetworkIndex index;
        Check(NetworkIndexAccess::LoadConfiguration(index) && index.ConfigurationError().empty() &&
              index.AddRoot(L"\\\\server\\new", &error) &&
              LoadNetworkRootsFile(path, roots, &error, &status) && roots.size() == 1 &&
              roots[0] == L"\\\\server\\new", L"valid empty load still permits add and persisted roundtrip");
    }
    {
        NetworkIndex index;
        index.RefreshConfiguration();
        const auto original = index.Roots();
        Check(original.size() == 1 && original.front().path == L"\\\\server\\new",
              L"live agent loads the saved configuration without network I/O");
        const std::vector<std::wstring> imported{L"\\\\192.0.2.10\\示例共享盘", L"\\\\server\\share\\设计资料"};
        const bool saved = SaveNetworkRootsFile(path, imported, &error);
        const auto bytes = Read(path);
        index.RefreshConfiguration();
        const auto updated = index.Roots();
        Check(saved && LoadNetworkRootsFile(path, roots, &error) && roots == imported &&
              bytes.find("示例共享盘") != std::string::npos &&
              updated.size() == 2 && updated[0].path == imported[0] && updated[1].path == imported[1] &&
              Read(path) == bytes, L"UTF-8 import replaces both live roots without rewriting the configuration");
        const bool corrupt = write("{broken");
        index.RefreshConfiguration();
        Check(corrupt && index.Roots().size() == 2 && !index.ConfigurationError().empty(),
              L"corrupt external configuration preserves working roots and reports an error");
        const bool cleared = write(R"({"version":1,"roots":[]})");
        index.RefreshConfiguration();
        Check(cleared && index.Roots().empty() && index.ConfigurationError().empty(),
              L"restoring an empty list clears both roots and the earlier error");
        const bool removed = DeleteFileW(path.c_str()) != FALSE;
        index.RefreshConfiguration();
        Check(removed && index.Roots().empty() && index.ConfigurationError().empty(),
              L"removing the configuration leaves no stale roots");
    }
    SetNetworkIndexHooks(nullptr);
    std::error_code cleanup_error;
    std::filesystem::remove_all(directory, cleanup_error);
    Check(!cleanup_error, L"remove isolated network configuration fixtures");
    if (cleanup_error) std::fprintf(stderr, "[FAIL] fixture cleanup: error=%d %s\n",
        cleanup_error.value(), cleanup_error.message().c_str());
    std::fprintf(stderr, "[DIAG] network-config completed failures=%d\n", failures);
    std::fflush(stderr);
    return failures ? 1 : 0;
}

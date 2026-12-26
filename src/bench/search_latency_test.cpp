// SPDX-License-Identifier: Apache-2.0
#include "../app/app_internal.h"
#include "../app/app_ui_schedule.h"
#include "../common/windows_compat.h"
#include "content_search_fixture.h"
#include <algorithm>
#include <array>
#include <charconv>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>

LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);

namespace {
using namespace pulse;
namespace files = std::filesystem;
constexpr int kSamples = 21;
constexpr int kFiles = 128;

void Require(bool ok, const char* stage) {
    if (!ok) throw std::runtime_error(stage);
}

// Same clock and units as ContentTiming in Pulse.Index.exe.
uint64_t Micros() {
    static const auto frequency = [] {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return f.QuadPart;
    }();
    LARGE_INTEGER t{};
    QueryPerformanceCounter(&t);
    return (t.QuadPart / frequency) * 1000000 + (t.QuadPart % frequency) * 1000000 / frequency;
}

struct FilenameHost {
    const std::wstring token = L"latency-" + std::to_wstring(GetCurrentProcessId());
    const std::wstring pipe = L"\\\\.\\pipe\\PulseIndex.Test." + token;
    HANDLE process = nullptr;

    void Start(const files::path& base) {
        wchar_t module[32768]{};
        GetModuleFileNameW(nullptr, module, ARRAYSIZE(module));
        const auto exe = files::path(module).parent_path() / L"Pulse.Index.exe";
        const auto cache = base / L"filename-db";
        files::create_directory(cache);
        auto command = L"\"" + exe.wstring() + L"\" --test-host " + token + L" \"" +
            (base / L"files").wstring() + L"\" \"" + cache.wstring() + L"\"";
        Require(SetEnvironmentVariableW(L"PULSE_INDEX_FEED_PIPE", pipe.c_str()) &&
            SetEnvironmentVariableW(L"PULSE_SEARCH_TRACE", (base / L"filename.csv").c_str()),
            "isolate filename feed and trace");
        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        Require(CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
            nullptr, nullptr, &si, &pi) != FALSE, "launch isolated filename host");
        process = pi.hProcess;
        CloseHandle(pi.hThread);
        // Per-file trace writes would distort the content scan. Its own timing log
        // supplies query start, first validated hit and scan completion.
        Require(SetEnvironmentVariableW(L"PULSE_SEARCH_TRACE", nullptr) &&
            SetEnvironmentVariableW(L"PULSE_CONTENT_TIMING_DIR", (base / L"timing").c_str()),
            "isolate content timing");
    }
    bool Stop() {
        if (!process) return true;
        HANDLE control = CreateFileW(pipe.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
            OPEN_EXISTING, 0, nullptr);
        if (control != INVALID_HANDLE_VALUE) {
            const auto header = index::MakeIndexHdr(index::REQ_IDX_TEST_SHUTDOWN, 0, 0);
            DWORD written = 0;
            WriteFile(control, &header, sizeof(header), &written, nullptr);
            CloseHandle(control);
        }
        const bool clean = WaitForSingleObject(process, 5000) == WAIT_OBJECT_0;
        if (!clean) {
            TerminateProcess(process, ERROR_CANCELLED);
            WaitForSingleObject(process, 5000);
        }
        CloseHandle(process);
        process = nullptr;
        return clean;
    }
    ~FilenameHost() { Stop(); }
};

// Route just the production search interactions. WM_CREATE would start the
// user's ordinary index clients and services.
LRESULT CALLBACK FixtureProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_COMMAND || msg == WM_INDEX_SEARCH || msg == WM_CONTENT_SEARCH ||
        (msg == WM_TIMER && wp == kTimerUiDeadline))
        return WndProc(hwnd, msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

struct Window {
    std::unique_ptr<AppState> state = std::make_unique<AppState>();
    void Initialize(const files::path& root) {
        auto& s = *state;
        s.isolatedTest = s.shot.active = true;
        s.appPrefs.persist = s.places.persist = s.ctxMenuPrefs.persist = s.searchHistory.persist = false;
        s.appPrefs.search_pinyin = false;
        WNDCLASSW wc{};
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpfnWndProc = FixtureProc;
        wc.lpszClassName = L"PulseSearchLatencyFixture";
        Require(RegisterClassW(&wc) && SetEnvironmentVariableW(L"PULSE_TEST_HIDDEN_SHOT", L"1"),
            "register hidden search fixture");
        s.hwnd = CreateWindowExW(WS_EX_NOACTIVATE, wc.lpszClassName, L"", WS_POPUP,
            -30000, -30000, 1100, 820, nullptr, nullptr, wc.hInstance, nullptr);
        Require(s.hwnd && s.compositor.Init(s.hwnd), "create hidden compositor");
        SetWindowLongPtrW(s.hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&s));
        s.renderer.SetCompositor(&s.compositor);
        s.compositor.RecreateTextFormats(1);
        s.window_tabs.EnsureDefault();
        s.pane = s.window_tabs.Active()->FocusedPane();
        ActiveTab(s)->current_path = root.wstring();
        s.hwndAddressEdit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL,
            0, 0, 300, 30, s.hwnd, nullptr, wc.hInstance, nullptr);
        Require(s.hwndAddressEdit != nullptr, "create native search edit");
        s.addressSearching = s.addressEditing = s.addressSearchCurrent = true;
        s.addressSearchAnimation = 1.0f;
        s.addressSearchRoot = root.wstring();
    }
    ~Window() {
        auto& s = *state;
        s.contentSearch.Stop();
        s.index.Stop();
        if (s.hwnd) {
            StopUiScheduling(s);
            DestroyWindow(s.hwnd);
            s.hwnd = s.hwndAddressEdit = nullptr;
        }
    }
};

template<class Ready>
bool Pump(Ready ready, DWORD timeout, uint64_t* dispatch = nullptr) {
    const auto end = GetTickCount64() + timeout;
    while (GetTickCount64() < end) {
        MSG msg{};
        if (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            if (dispatch && msg.message == WM_TIMER && msg.wParam == kTimerUiDeadline)
                *dispatch = Micros();
            DispatchMessageW(&msg);
        } else {
            MsgWaitForMultipleObjectsEx(0, nullptr, 50, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        }
        if (ready()) return true;
    }
    return false;
}

struct Sample {
    bool content, hit;
    uint64_t generation = 0, input = 0, dispatch = 0, paint = 0, drawn = 0;
    uint64_t host_begin = 0, host_ready = 0;
};

Sample Measure(AppState& s, bool content, bool hit, int iteration) {
    auto& tab = *ActiveTab(s);
    const auto suffix = std::to_wstring(1000 + iteration);
    const auto query = (content ? L"bodymarker" : L"namemarker") + suffix + (hit ? L"" : L"absent");
    const auto expected = L"namemarker" + suffix + L".txt";
    s.addressSearchContent = content;
    Sample sample{content, hit};
    sample.input = Micros();
    Require(SetWindowTextW(s.hwndAddressEdit, query.c_str()) && s.addressLiveDue,
        "EN_CHANGE schedules live search");
    const bool complete = Pump([&] {
        if (s.addressLiveDue) return false;
        if (!sample.generation) {
            sample.generation = tab.pending_generation;
            Require(sample.generation && tab.search_input_text == query, "submitted search generation");
        }
        Require(tab.banner_type != app::BannerType::SearchIncomplete && !tab.content_scan_error &&
            !tab.content_subscription_error, "search finished without provider errors");
        if (tab.loading || tab.search_retaining_results) return false;
        if (!sample.drawn) {
            if (hit && (!tab.EntryCount() || tab.EntryAt(0).change_record_only)) return false;
            if (!hit && tab.pending_generation) return false;
            Require(tab.EntryCount() == size_t(hit) && (!hit || tab.EntryAt(0).name == expected),
                "exact hit or completed empty page");
            s.first_frame_drawn = false;
            sample.paint = Micros();
            Render(s);
            sample.drawn = Micros();
            const auto& pane = s.hitTestVm.pane;
            Require(s.first_frame_drawn && !s.compositor.NeedsRecovery() && pane.is_search &&
                pane.path == tab.current_path && !pane.loading && !pane.search_retaining_results &&
                pane.EntryCount() == size_t(hit), "render current result page");
        }
        return !tab.pending_generation && !tab.search_content_active;
    }, 15000, &sample.dispatch);
    if (!complete) std::printf("[INFO] content=%d hit=%d generation=%llu pending=%llu loading=%d rows=%zu\n",
        content, hit, sample.generation, static_cast<uint64_t>(tab.pending_generation), tab.loading, tab.EntryCount());
    Require(complete && tab.EntryCount() == size_t(hit) && (!content || tab.content_count_final),
        "query completed with expected final count");
    return sample;
}

uint64_t Counter(std::string_view line, std::string_view key) {
    const auto offset = line.find(key);
    Require(offset != line.npos, "missing timing field");
    uint64_t value = 0;
    const auto parsed = std::from_chars(line.data() + offset + key.size(), line.data() + line.size(), value);
    Require(parsed.ec == std::errc{}, "invalid timing counter");
    return value;
}

// Join after measurement. The filename trace lacks generation IDs, so keep
// exactly one outstanding query and reject ambiguous host intervals.
void ReadTimings(const files::path& base, std::vector<Sample>& samples) {
    std::ifstream trace(base / "filename.csv");
    std::string line;
    while (std::getline(trace, line)) {
        const bool start = line.find(",filename_query_begin,") != line.npos;
        if (!start && line.find(",filename_query_done,") == line.npos) continue;
        const uint64_t ticks = Counter(line, "");
        const uint64_t frequency = Counter(line, ",");
        Require(frequency != 0, "filename timing clock");
        const auto time = ticks / frequency * 1000000 + ticks % frequency * 1000000 / frequency;
        for (auto& s : samples) {
            if (s.content || time < s.dispatch || time > s.paint) continue;
            auto& stamp = start ? s.host_begin : s.host_ready;
            Require(!stamp, "ambiguous filename trace");
            stamp = time;
        }
    }
    for (const auto& file : files::directory_iterator(base / "timing")) {
        // ContentTiming also copies each finish record to .summary.jsonl.
        // Read only the primary stream and its rotation, keeping duplicate
        // detection strict for distinct scans of a measured generation.
        const auto name = file.path().filename().wstring();
        if (!name.starts_with(L"content-timing-") || name.ends_with(L".summary.jsonl") ||
            name.ends_with(L".summary.jsonl.1")) continue;
        std::ifstream log(file.path());
        while (std::getline(log, line)) {
            if (line.find("\"event\":\"finish\"") == line.npos) continue;
            const auto generation = Counter(line, "\"generation\":");
            for (auto& s : samples) {
                if (!s.content || s.generation != generation) continue;
                Require(!s.host_begin && line.find("\"cancelled\":false") != line.npos &&
                    Counter(line, "\"cache_wait\":{\"count\":") &&
                    Counter(line, "\"error\":") == 0 && Counter(line, "\"hits\":") == uint64_t(s.hit),
                    "unique successful cached content scan");
                s.host_begin = Counter(line, "\"qpc_start_us\":");
                const auto elapsed = Counter(line, s.hit ? "\"first_hit_us\":" : "\"elapsed_us\":");
                Require(!s.hit || elapsed, "first validated content hit");
                s.host_ready = s.host_begin + elapsed;
            }
        }
    }
}

void Report(const files::path& base, const std::vector<Sample>& samples) {
    constexpr std::array labels{"debounce", "submit_to_host", "host", "delivery_and_apply", "render", "total"};
    std::ofstream report(base / "latency.csv");
    report << "mode,case,generation";
    for (auto label : labels) report << ',' << label << "_us";
    report << '\n';
    for (bool content : {false, true}) for (bool hit : {true, false}) {
        const char* mode = content ? "cached-content" : "indexed-filename";
        const char* kind = hit ? "hit" : "miss";
        std::array<std::vector<uint64_t>, labels.size()> columns;
        for (const auto& s : samples) {
            if (s.content != content || s.hit != hit) continue;
            Require(s.input <= s.dispatch && s.dispatch <= s.host_begin && s.host_begin <= s.host_ready &&
                s.host_ready <= s.paint && s.paint < s.drawn, "complete monotonic cross-process timestamps");
            report << mode << ',' << kind << ',' << s.generation;
            const std::array values{s.dispatch - s.input, s.host_begin - s.dispatch, s.host_ready - s.host_begin,
                s.paint - s.host_ready, s.drawn - s.paint, s.drawn - s.input};
            for (size_t i = 0; i < columns.size(); ++i) {
                columns[i].push_back(values[i]);
                report << ',' << values[i];
            }
            report << '\n';
        }
        std::printf("[INFO] %s %s n=%d P50/P95 ms", mode, kind, kSamples);
        for (size_t i = 0; i < labels.size(); ++i) {
            auto& col = columns[i];
            Require(col.size() == kSamples, "complete sample set");
            std::sort(col.begin(), col.end());
            std::printf(" %s=%.3f/%.3f", labels[i], static_cast<double>(col[kSamples / 2]) / 1000,
                static_cast<double>(col[(95 * kSamples + 99) / 100 - 1]) / 1000);
        }
        std::puts("");
    }
    Require(report.flush().good(), "write latency.csv");
}

void Run() {
    bench::ContentSearchFixture fixture;
    if (!fixture.Initialize(L"bench_data", L"search-latency")) throw std::runtime_error(fixture.Stage());
    const auto& base = fixture.Root();
    const auto root = base / L"files";
    std::printf("[INFO] fixture=%ls files=%d viewport=1100x820 hidden EndDraw, no Present\n", base.c_str(), kFiles);
    files::create_directory(root);
    for (int i = 0; i < kFiles; ++i) {
        std::ofstream file(root / (L"namemarker" + std::to_wstring(1000 + i) + L".txt"));
        file << "text for search benchmark bodymarker" << 1000 + i << '\n';
        Require(file.flush().good(), "write isolated search corpus");
    }
    FilenameHost host;
    host.Start(base);
    index::ContentIndexConfig config;
    config.roots = {{root.wstring()}};
    {
        index::ContentSearchClient writer;
        Require(writer.SetDatabasePathForTesting(fixture.DatabasePath()), "isolate cache builder");
        writer.Start(nullptr, 0, index::ContentAgentMode::LegacyWriter);
        writer.Configure(config);
        const bool ready = Pump([&] {
            const auto status = writer.GetStatus();
            return !status.indexing && !status.pending_files && !status.error && status.indexed_files == kFiles;
        }, 30000);
        if (!ready) {
            const auto status = writer.GetStatus();
            std::printf("[INFO] cache indexed=%llu pending=%llu error=%lu\n",
                status.indexed_files, status.pending_files, status.error);
        }
        Require(ready, "build complete private body cache");
        writer.Stop();
    }
    std::vector<Sample> samples;
    {
        Window window;
        window.Initialize(root);
        auto& s = *window.state;
        Require(s.contentSearch.SetDatabasePathForTesting(fixture.DatabasePath()), "isolate instant client");
        s.index.Start(s.hwnd, WM_INDEX_NOTIFY, WM_INDEX_SEARCH, host.pipe);
        s.contentSearch.Start(s.hwnd, WM_CONTENT_SEARCH, index::ContentAgentMode::Instant);
        Require(Pump([&] {
            return s.index.Connected() && s.index.Revision() && s.contentSearch.ConfigurationReady() &&
                index::config_storage::SameConfig(s.contentSearch.GetConfig(), config);
        }, 15000), "connect to isolated index and load cached scope");
        for (bool content : {false, true}) {
            // Alternate hits and misses, with one unmeasured pair per mode.
            for (int i = 0; i <= kSamples; ++i) for (bool hit : {true, false}) {
                const auto sample = Measure(s, content, hit, i);
                if (i) samples.push_back(sample);
            }
        }
    }
    Require(host.Stop(), "clean test host shutdown");
    Require(fixture.ConfigurationMatches(config) && fixture.DefaultConfigurationUnchanged() &&
        fixture.LocatorUnchanged(), "private configuration and storage sentinels");
    ReadTimings(base, samples);
    Report(base, samples);
    std::puts("[PASS] indexed filename and cached content input to hidden result draw");
}
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    pulse::compat::EnableDpiAwareness();
    if (FAILED(OleInitialize(nullptr))) return 2;
    int result = 0;
    try {
        pulse::l10n::Initialize(GetModuleHandleW(nullptr), L"en-US");
        Run();
    } catch (const std::exception& e) {
        std::printf("[FAIL] %s\n", e.what());
        result = 1;
    }
    OleUninitialize();
    return result;
}

// SPDX-License-Identifier: Apache-2.0
#include "../app/app_internal.h"
#include "../common/windows_compat.h"
#include "../common/display_path.h"
#include "../common/user_storage.h"
#include "../ui/fluent_menu.h"
#include "resource_latency.h"
#include <filesystem>

LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);

namespace pulse::ui {
struct FluentMenuTestPeer {
    static bool Visible(FluentMenu& menu) {
        return menu.IsOpen() && menu.present_alpha_ && IsWindowVisible(menu.hwnd_);
    }
};
}

namespace {
using namespace pulse;
using namespace pulse::bench;
namespace files = std::filesystem;

template<class Predicate>
void Pump(Predicate done, DWORD timeout = 30000) {
    const auto start = GetTickCount64();
    while (!done()) {
        Require(GetTickCount64() - start < timeout, "message timeout");
        MSG msg{};
        if (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        } else {
            MsgWaitForMultipleObjectsEx(0, nullptr, 10, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        }
    }
}

void Paint(AppState& s) {
    s.first_frame_drawn = false;
    Render(s);
    Require(s.first_frame_drawn && !s.compositor.NeedsRecovery(), "render failed");
}

void Ready(AppState& s, const std::wstring& path, size_t count) {
    Pump([&] {
        const auto* t = ActiveTab(s);
        return t && t->current_path == path && !t->loading && t->snapshot_path == path &&
            !t->snapshot_provisional && !t->pending_generation && t->EntryCount() == count;
    });
    Paint(s);
    const auto& pane = s.hitTestVm.pane;
    Require(pane.path == path::FriendlyPathText(path) && !pane.loading && pane.EntryCount() == count,
        "stale first screen");
}

template<class Action>
void Measure(const char* name, int count, Action action) {
    std::vector<double> times;
    for (int i = 0; i < count; ++i) {
        const auto start = Clock::now();
        action(i);
        times.push_back(Milliseconds(start));
        std::printf("[SAMPLE] %s %d %.4f\n", name, i, times.back());
    }
    Report(name, times);
}

// Observe the first nontransparent frame on the private desktop. This includes
// up to one timer tick of observation delay, and excludes the exit animation.
struct Popup {
    static inline AppState* owner = nullptr;
    static inline bool shown = false;
    static inline ULONGLONG deadline = 0;
    static void CALLBACK Check(HWND, UINT, UINT_PTR, DWORD) {
        if (!owner || !owner->menu || !owner->menu->IsOpen()) return;
        shown = ui::FluentMenuTestPeer::Visible(*owner->menu);
        if (shown || GetTickCount64() > deadline) owner->menu->Dismiss();
    }
    static void Show(AppState& s) {
        owner = &s;
        shown = false;
        deadline = GetTickCount64() + 3000;
        const auto timer = SetTimer(nullptr, 0, USER_TIMER_MINIMUM, Check);
        Require(timer != 0, "popup timer");
        ShowItemContextMenu(s, {400, 200});
        KillTimer(nullptr, timer);
        owner = nullptr;
        Require(shown, "menu did not reach visible state");
    }
};

void Scroll(AppState& s) {
    const auto start = Clock::now();
    auto last = start;
    std::vector<double> work, intervals, draw, present;
    const auto initial = ActiveTab(s)->scroll_y;
    const auto timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
        TIMER_MODIFY_STATE | SYNCHRONIZE);
    Require(timer != nullptr, "frame timer");
    for (int i = 0; i < 180; ++i) {
        const auto target = start + std::chrono::nanoseconds((i + 1LL) * 1000000000LL / 60);
        while (Clock::now() < target) {
            LARGE_INTEGER due{};
            due.QuadPart = (std::min)(-1LL, std::chrono::duration_cast<std::chrono::nanoseconds>(
                Clock::now() - target).count() / 100);
            Require(SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE) != FALSE, "schedule frame");
            if (MsgWaitForMultipleObjectsEx(1, &timer, 500, QS_ALLINPUT, MWMO_INPUTAVAILABLE) == WAIT_OBJECT_0)
                break;
            MSG msg{};
            if (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        }
        const auto begin = Clock::now();
        if (i % 3 == 0) StartSmoothScroll(s, 96);
        Paint(s);
        const auto end = Clock::now();
        work.push_back(Milliseconds(begin, end));
        draw.push_back(s.timing.draw_ms);
        present.push_back(s.timing.present_ms);
        if (i) intervals.push_back(Milliseconds(last, end));
        last = end;
    }
    CloseHandle(timer);
    Require(ActiveTab(s)->scroll_y > initial + 1000, "scroll did not advance");
    Report("frame_work", work);
    Report("frame_draw", draw);
    Report("frame_present", present);
    Report("frame_interval", intervals);
}

void Run(AppState& s, const files::path& root) {
    const auto a = (root / "a").wstring(), b = (root / "b").wstring(), large = (root / "large").wstring();
    Measure("navigate", 20, [&](int i) {
        const auto& path = i % 2 ? a : b;
        NavigateTo(s, path);
        Ready(s, path, 128);
    });
    ActiveTab(s)->SelectOnly(0);
    Paint(s);
    Measure("menu", 20, [&](int) { Popup::Show(s); });
    NewTab(s, b);
    Ready(s, b, 128);
    Measure("switch", 20, [&](int i) {
        SwitchTab(s, i % 2);
        Paint(s);
        Require(s.hitTestVm.pane.path == path::FriendlyPathText(i % 2 ? b : a) && s.hitTestVm.pane.EntryCount() == 128,
            "switched to wrong tab");
    });
    CloseActiveTab(s);
    Resources("before_tabs");
    Measure("open", 100, [&](int i) {
        const auto& path = i % 2 ? a : b;
        NewTab(s, path);
        Ready(s, path, 128);
    });
    Require(s.window_tabs.items.size() == 101, "tab count after open");
    Resources("tabs_open");
    Measure("close", 100, [&](int) {
        CloseActiveTab(s);
        Paint(s);
    });
    Require(s.window_tabs.items.size() == 1, "tab count after close");
    Resources("tabs_closed");
    std::vector<double> times, complete;
    for (int i = 0; i < 10; ++i) {
        const auto start = Clock::now();
        NavigateTo(s, large);
        Pump([&] {
            const auto* tab = ActiveTab(s);
            return tab && tab->snapshot_path == large && !tab->loading && tab->EntryCount() >= 64;
        });
        Paint(s);
        Require(s.hitTestVm.pane.path == path::FriendlyPathText(large) && !s.hitTestVm.pane.loading &&
            s.hitTestVm.pane.EntryCount() >= 64, "large folder has no visible rows");
        times.push_back(Milliseconds(start));
        std::printf("[SAMPLE] large %d %.4f rows=%zu\n", i, times.back(), size_t(s.hitTestVm.pane.EntryCount()));
        Ready(s, large, 100000);
        complete.push_back(Milliseconds(start));
        if (i == 0) Scroll(s);
        NavigateTo(s, a);
        Ready(s, a, 128);
    }
    Report("large", times);
    Report("large_complete", complete);
    Resources("before_bursts");
    Measure("burst", 20, [&](int) {
        for (int i = 0; i < 5; ++i) {
            NavigateTo(s, large);
            NavigateTo(s, b);
        }
        NavigateTo(s, a);
        Ready(s, a, 128);
    });
    const auto settle = GetTickCount64();
    Pump([&] { return GetTickCount64() - settle >= 1000; });
    Ready(s, a, 128);
    Resources("after_bursts");
}

uint64_t Ticks(FILETIME t) {
    return (uint64_t{t.dwHighDateTime} << 32) | t.dwLowDateTime;
}
}

int wmain(int argc, wchar_t** argv) try {
    using namespace pulse;
    using namespace pulse::bench;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    Require(argc == 3, "usage: interaction_latency_test <fixture-id> <run|warm|cold-number>");
    const std::wstring id = argv[1], mode = argv[2];
    for (const auto& part : {id, mode})
        Require(!part.empty() && part.find_first_not_of(L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")
            == std::wstring::npos, "invalid identifier");
    const files::path root = pulse::fs::NormalizePath((files::path("bench_data") / (L"interaction-" + id)).wstring());
    Require(files::is_regular_file(root / "ready"), "prepare the data set first");
    const auto profile = root / (L"profile-" + mode);
    if (mode.starts_with(L"cold")) Require(!files::exists(profile), "cold profile reused");
    files::create_directories(profile);
    storage::OverrideDefaultRootForTesting(profile.wstring());
    const auto desktop = CreateDesktopW((L"PulseLatency-" + std::to_wstring(GetCurrentProcessId())).c_str(),
        nullptr, nullptr, 0, GENERIC_ALL, nullptr);
    Require(desktop && SetThreadDesktop(desktop), "private desktop unavailable");
    compat::EnableDpiAwareness();
    Require(SUCCEEDED(OleInitialize(nullptr)), "COM initialization");
    WNDCLASSW wc{};
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpfnWndProc = WndProc;
    wc.lpszClassName = L"PulseInteractionLatency";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    Require(RegisterClassW(&wc) != 0, "register fixture");
    auto state = std::make_unique<AppState>();
    auto& s = *state;
    s.isolatedTest = true;
    s.shot_scale_override = 1.0f;
    s.appPrefs.persist = s.places.persist = s.ctxMenuPrefs.persist = s.searchHistory.persist = false;
    s.open_path = (root / "a").wstring();
    const auto hwnd = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_NOREDIRECTIONBITMAP,
        wc.lpszClassName, L"Pulse latency", WS_OVERLAPPEDWINDOW, 0, 0, 1280, 900,
        nullptr, nullptr, wc.hInstance, &s);
    Require(hwnd != nullptr, "window creation");
    KillTimer(hwnd, kTimerDeferredStartup);
    try {
        Ready(s, (root / "a").wstring(), 128);
        SendMessageW(hwnd, WM_NULL, 0, 0);
        FILETIME now{}, created{}, exited{}, kernel{}, user{};
        GetSystemTimePreciseAsFileTime(&now);
        Require(GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user), "process start time");
        std::printf("[START] %ls ms=%.4f scale=%.2f\n", mode.c_str(),
            static_cast<double>(Ticks(now) - Ticks(created)) / 10000, s.scale);
        if (mode == L"run") Run(s, root);
    } catch (...) {
        DestroyWindow(hwnd);
        throw;
    }
    DestroyWindow(hwnd);
    state.reset();
    OleUninitialize();
    return 0;
} catch (const std::exception& error) {
    std::fprintf(stderr, "[FAIL] %s\n", error.what());
    return 1;
}

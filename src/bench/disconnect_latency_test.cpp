// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.

#include "resource_latency.h"
#include "../app/unc_probe_scheduler.h"
#include "../fs/fs_net_cache.h"
#include <future>

namespace pulse::fs {
// The probe fixture exercises no directory snapshots.
std::wstring NetCacheTestDirectory() { return {}; }
}

namespace {
using namespace pulse::bench;
using namespace pulse::fs;
constexpr UINT kResult = WM_APP + 71;

UncProbeResult Receive(HWND hwnd) {
    const auto deadline = Clock::now() + std::chrono::seconds(5);
    while (Clock::now() < deadline) {
        MSG message{};
        if (PeekMessageW(&message, hwnd, kResult, kResult, PM_REMOVE)) {
            std::unique_ptr<UncProbeResult> result(reinterpret_cast<UncProbeResult*>(message.lParam));
            if (result) return std::move(*result);
        } else {
            MsgWaitForMultipleObjectsEx(0, nullptr, 100, QS_POSTMESSAGE, MWMO_INPUTAVAILABLE);
        }
    }
    throw std::runtime_error("probe result missing");
}

void Measure(HWND hwnd) {
    std::puts("[CONFIG] local hook only, default 1500ms timeout, logical supersession, no SMB traffic");
    Resources("before");
    const std::wstring path = L"\\\\probe-fixture.invalid\\share";
    pulse::app::UncProbeScheduler scheduler;
    std::vector<double> timeout, recovery, release;
    for (int sample = 1; sample <= 20; ++sample) {
        // Hold the physical call past its logical timeout and a successful newer request.
        std::promise<void> gate;
        SetUncProbeHookForTest([ready = gate.get_future().share()](const std::wstring&) {
            ready.wait_for(std::chrono::seconds(8));
            SetLastError(ERROR_NETNAME_DELETED);
            return false;
        });
        const auto old = scheduler.Begin(path);
        const auto start = Clock::now();
        Require(StartUncProbe(hwnd, kResult, path, old), "blocked probe not admitted");
        const auto offline = Receive(hwnd);
        Require(!offline.final && offline.status == NetStatus::Offline && offline.error_code == ERROR_TIMEOUT
            && scheduler.Accept(offline.unc, offline.probe_id, false) && scheduler.Finish(offline.probe_id),
            "expected provisional offline result");
        timeout.push_back(Milliseconds(start));
        const auto usage = UncProbeResourcesForTest();
        Require(usage.live == 1 && usage.retired == 1, "blocked provider lost its physical slot");
        if (sample == 1) Resources("blocked");

        SetUncProbeHookForTest([](const std::wstring&) { return true; });
        const auto retry = Clock::now();
        const auto current = scheduler.Begin(path);
        Require(StartUncProbe(hwnd, kResult, path, current), "retry not admitted");
        const auto online = Receive(hwnd);
        Require(online.final && online.status == NetStatus::Online &&
            scheduler.Accept(online.unc, online.probe_id) && scheduler.Finish(online.probe_id),
            "retry did not recover");
        recovery.push_back(Milliseconds(retry));

        const auto unblocked = Clock::now();
        gate.set_value();
        const auto late = Receive(hwnd);
        Require(late.final && late.probe_id == old && late.error_code == ERROR_NETNAME_DELETED &&
            !scheduler.Accept(late.unc, late.probe_id), "late failure overwrote recovery");
        while (UncProbeResourcesForTest().live && Milliseconds(unblocked) < 2000) SwitchToThread();
        Require(!UncProbeResourcesForTest().live, "provider slot leaked");
        release.push_back(Milliseconds(unblocked));
        std::printf("[SAMPLE] id=%d offline_ms=%.4f retry_ms=%.4f drain_ms=%.4f\n",
            sample, timeout.back(), recovery.back(), release.back());
    }
    Resources("drained");
    Report("logical_offline", timeout);
    Report("retry_online", recovery);
    Report("reject_late_and_release", release);
}
}

int main() {
    HWND hwnd = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE,
        nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!hwnd) return 2;
    int result = 0;
    try {
        Measure(hwnd);
        std::puts("[PASS] simulated disconnect, retry and stale result rejection");
    } catch (const std::exception& error) {
        std::printf("[FAIL] %s\n", error.what());
        result = 1;
    }
    pulse::fs::SetUncProbeHookForTest({});
    DestroyWindow(hwnd);
    return result;
}

// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.

#pragma once
#include <windows.h>
#include <psapi.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <vector>

namespace pulse::bench {
using Clock = std::chrono::steady_clock;

inline double Milliseconds(Clock::time_point start, Clock::time_point finish = Clock::now()) {
    return std::chrono::duration<double, std::milli>(finish - start).count();
}

inline void Require(bool ok, const char* diagnostic) {
    if (!ok) throw std::runtime_error(diagnostic);
}

inline void Report(const char* metric, std::vector<double> times) {
    Require(!times.empty(), "no samples");
    std::sort(times.begin(), times.end());
    const size_t n = times.size();
    const double median = (times[(n - 1) / 2] + times[n / 2]) / 2;
    const size_t rank = static_cast<size_t>(std::ceil(0.95 * static_cast<double>(n)));
    std::printf("[SUMMARY] %s n=%zu median_ms=%.4f p95_ms=%.4f max_ms=%.4f\n",
        metric, n, median, times[rank - 1], times.back());
}

// Process peaks include fixture setup. Helper processes and GPU residency are separate.
inline void Resources(const char* phase) {
    PROCESS_MEMORY_COUNTERS_EX memory{};
    DWORD handles = 0;
    HANDLE process = GetCurrentProcess();
    Require(GetProcessMemoryInfo(process, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory))
        && GetProcessHandleCount(process, &handles), "cannot read process counters");
    std::printf("[HOST] %s ws_KiB=%zu private_KiB=%zu peak_ws_KiB=%zu peak_commit_KiB=%zu handles=%lu\n",
        phase, memory.WorkingSetSize / 1024, memory.PrivateUsage / 1024, memory.PeakWorkingSetSize / 1024,
        memory.PeakPagefileUsage / 1024, handles);
}
} // namespace pulse::bench

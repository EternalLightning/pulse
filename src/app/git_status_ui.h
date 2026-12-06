// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "../fs/fs_watch.h"
#include <atomic>
#include <cstdint>

namespace pulse {

struct AppState;

namespace app {
struct GitStatusRefresh;

struct GitStatusWatch {
    fs::DirWatch watch;
    std::shared_ptr<std::atomic<uint64_t>> revision = std::make_shared<std::atomic<uint64_t>>(0);
};
}

bool TickGitStatus(AppState& s);
void StopGitStatus(AppState& s);

} // namespace pulse

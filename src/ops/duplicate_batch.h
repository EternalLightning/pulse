// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "../common/file_identity.h"
#include <array>
#include <atomic>
#include <cstdint>
#include <vector>

namespace pulse::ops {

struct DuplicateMember {
    std::wstring path;
    FileIdentity identity;
    uint64_t modified = 0;
};

struct DuplicateSet {
    uint32_t id = 0;
    uint64_t size = 0;
    std::array<uint8_t, 32> digest{};
    DuplicateMember keeper;
    std::vector<DuplicateMember> extras;
};

// Session-only evidence. The model can revoke a queued selection, never edit it.
struct DuplicateBatch {
    std::vector<DuplicateSet> groups;
    std::atomic_bool revoked = false;
};

} // namespace pulse::ops

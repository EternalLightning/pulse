// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once

#include "../common/file_identity.h"

namespace pulse::ops {

using FileIdentity = pulse::FileIdentity;
using pulse::ReadFileIdentity;

// IDs survive in-place edits. Undo of a copy or creation also needs its version.
struct ProducedVersion {
    uint64_t size = 0;
    uint64_t written = 0;
    uint64_t changed = 0;
    DWORD kind = 0;
    bool operator==(const ProducedVersion&) const = default;
};

} // namespace pulse::ops

// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once

#include <array>
#include <atomic>
#include <string>

namespace pulse {

struct FileCheckHashes {
    std::array<std::wstring, 5> values;
    std::wstring message;
    bool ok = false;
};

FileCheckHashes RunFileCheckHash(const std::wstring& file, const std::wstring& manifest,
                                 bool english, const std::atomic_bool& cancel, int algorithm = -1);
std::wstring SaveFileCheckHash(const std::wstring& file, const std::wstring& output,
                               const std::wstring& value, bool english);

} // namespace pulse

// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once

#include "../common/utf8_file.h"

#include <array>
#include <cstdio>
#include <cstring>

namespace pulse::shell {
struct HostLogLine {
    std::array<char, 512> bytes{};
    size_t length = 0;
};

inline HostLogLine FormatHostLogLine(unsigned long process_id, const wchar_t* message) {
    HostLogLine line;
    const auto prefix = static_cast<size_t>(
        std::snprintf(line.bytes.data(), line.bytes.size(), "[%lu] ", process_id));
    std::vector<uint8_t> utf8;
    if (!EncodeUtf8Bytes(message, utf8)) return {};
    const size_t capacity = line.bytes.size() - 1;
    size_t count = (std::min)(utf8.size(), capacity - prefix);
    while (count < utf8.size() && (utf8[count] & 0xC0) == 0x80) --count;
    if (count) std::memcpy(line.bytes.data() + prefix, utf8.data(), count);
    line.length = prefix + count;
    if (count == utf8.size() && line.length < capacity) line.bytes[line.length++] = '\n';
    return line;
}
}

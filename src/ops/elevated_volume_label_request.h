// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once

#include "../common/path_utils.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace pulse::ops {

inline constexpr std::array<uint8_t, 4> kVolumeLabelRequestMagic{'V', 'L', 0, 1};
inline constexpr size_t kMaxLabelLength = 32767;

struct VolumeLabelRequest {
    std::wstring root;
    std::wstring label;
};

inline std::vector<uint8_t> EncodeVolumeLabel(std::wstring_view source, std::wstring_view label) {
    if (!path::IsDriveRootPath(source) || label.size() > kMaxLabelLength ||
        label.find(L'\0') != std::wstring_view::npos) return {};
    const auto root = path::StripExtendedPathPrefix(source);
    std::vector<uint8_t> bytes(5 + label.size() * sizeof(wchar_t));
    std::copy(kVolumeLabelRequestMagic.begin(), kVolumeLabelRequestMagic.end(), bytes.begin());
    bytes[4] = static_cast<uint8_t>(root.front());
    if (!label.empty())
        std::memcpy(bytes.data() + 5, label.data(), label.size() * sizeof(wchar_t));
    return bytes;
}
inline bool DecodeVolumeLabel(std::span<const uint8_t> bytes, VolumeLabelRequest& request) {
    if (bytes.size() < 5 || (bytes.size() - 5) % sizeof(wchar_t) ||
        (bytes.size() - 5) / sizeof(wchar_t) > kMaxLabelLength ||
        !std::equal(kVolumeLabelRequestMagic.begin(), kVolumeLabelRequestMagic.end(), bytes.begin())) return false;
    const wchar_t drive = static_cast<wchar_t>(bytes[4]);
    if (!((drive >= L'A' && drive <= L'Z') || (drive >= L'a' && drive <= L'z'))) return false;
    request.root = std::wstring(1, drive) + L":\\";
    request.label.resize((bytes.size() - 5) / sizeof(wchar_t));
    if (!request.label.empty())
        std::memcpy(request.label.data(), bytes.data() + 5, bytes.size() - 5);
    return request.label.find(L'\0') == std::wstring::npos;
}

} // namespace pulse::ops

// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "../common/localization.h"
#include "../index/content_index.h"
#include <array>

namespace pulse::app {
inline constexpr std::array kContentEncodingLabels{
    l10n::StringId::ContentIndexAutoEncoding, l10n::StringId::ContentIndexUtf8Encoding,
    l10n::StringId::ContentIndexSystemEncoding, l10n::StringId::ContentIndexGbEncoding};

inline int ContentEncodingSelection(const index::ContentIndexConfig& config) {
    const auto encoding = config.roots.empty() ? config.default_encoding : config.roots.front().encoding;
    for (const auto& root : config.roots)
        if (root.encoding != encoding) return -1;
    return static_cast<int>(encoding);
}
} // namespace pulse::app

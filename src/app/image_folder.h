// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "../common/preview_extensions.h"
#include "../fs/fs_enum.h"
#include <span>

namespace pulse::app {

// Use only enumerated names. Never open images or hydrate cloud placeholders.
template<class Cancelled>
bool IsImageFolder(std::span<const fs::DirEntry> rows, Cancelled cancelled) {
    bool found = false;
    size_t count = 0;
    for (const auto& entry : rows) {
        if ((++count & 1023u) == 0 && cancelled()) return false;
        if (entry.is_dir || (entry.attrs & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))) continue;
        const auto dot = entry.name.rfind(L'.');
        if (dot == std::wstring::npos || entry.name.size() - dot > 8) return false;
        wchar_t ext[8]{};
        const auto length = entry.name.size() - dot;
        for (size_t i = 0; i < length; ++i) {
            const wchar_t c = entry.name[dot + i];
            ext[i] = c >= L'A' && c <= L'Z' ? static_cast<wchar_t>(c + L'a' - L'A') : c;
        }
        const std::wstring_view suffix(ext, length);
        if (!preview::IsImageExtension(suffix) && !preview::IsVectorExtension(suffix) &&
            !preview::IsMetaFileExtension(suffix) &&
            !preview::IsOneOf(suffix, {L".avif", L".heif", L".jxl", L".dng", L".cr2", L".cr3", L".nef", L".arw"}))
            return false;
        found = true;
    }
    return found;
}

} // namespace pulse::app

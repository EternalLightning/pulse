// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "../model/view_mode.h"
#include <string>

namespace pulse::fs { struct DirEntry; }
namespace pulse::model { class PlacesCatalog; }

namespace pulse::ui {

class MainRenderer;

struct FileRowTooltipContext {
    const std::wstring& directory;
    model::ViewMode mode;
    const model::PlacesCatalog* places = nullptr;
    bool (*is_cloud_path)(const std::wstring&) = nullptr;
    int pane = 0;
    const std::wstring* flat_root = nullptr;
};

std::wstring FileRowTooltip(const MainRenderer& renderer, const fs::DirEntry& entry,
                            const FileRowTooltipContext& context);

} // namespace pulse::ui

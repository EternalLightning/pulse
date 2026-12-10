// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once
#include "app_model.h"
#include "network_locations.h"
#include "../common/localization.h"
#include "../ui/ui_renderer.h"
#include <span>

namespace pulse::app {
inline void AppendSystemNetworkLocations(ui::SidebarGroup& networks,
    const std::vector<SidebarEntry>& imported, std::span<const std::wstring> hidden) {
    ui::SidebarItem browse;
    browse.label = l10n::Get(l10n::StringId::NetworkBrowseDevices);
    browse.path = L"pulse:networks";
    browse.icon_glyph = L"\xE968";
    browse.fallback_text = L"Net";
    browse.icon_color = ui::HexColor(0x38BDF8);
    networks.items.insert(networks.items.begin(), std::move(browse));
    for (const auto& entry : imported) {
        if (std::any_of(hidden.begin(), hidden.end(),
            [&](const auto& path) { return SameNetworkLocation(path, entry.path); })) continue;
        if (std::any_of(networks.items.begin(), networks.items.end(),
            [&](const auto& item) { return SameNetworkLocation(item.path, entry.path); })) continue;
        ui::SidebarItem item;
        item.label = entry.label;
        item.detail = entry.detail;
        item.path = entry.path;
        item.icon_glyph = L"\xE968";
        item.fallback_text = L"Net";
        item.icon_color = ui::HexColor(0x38BDF8);
        networks.items.push_back(std::move(item));
    }
}
}

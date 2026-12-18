// SPDX-License-Identifier: Apache-2.0
#include "file_row_tooltip.h"
#include "cloud_status.h"
#include "ui_renderer.h"
#include "../common/display_path.h"
#include "../common/known_folder_labels.h"
#include "../common/localization.h"
#include "../common/path_utils.h"
#include "../common/text_format.h"
#include "../fs/cloud_sync_probe.h"
#include "../model/drive_labels.h"
#include "../model/places.h"

namespace pulse::ui {

std::wstring FileRowTooltip(const MainRenderer& renderer, const fs::DirEntry& entry,
                            const FileRowTooltipContext& context) {
    std::wstring tooltip = pulse::format::DriveDisplayName(entry);
    if (!entry.change_type_text.empty()) {
        tooltip += L"  " + entry.change_type_text.Get() + L"  " + entry.full_path;
        if (!entry.change_old_path.empty() && entry.change_old_path != entry.full_path)
            tooltip += L" (" + entry.change_old_path.Get() + L" → " + entry.full_path + L")";
        return tooltip;
    }
    std::wstring full = entry.full_path;
    if (full.empty() && !fs::IsVirtualPath(context.directory)) {
        full = context.directory;
        if (!full.empty() && !full.ends_with(L"\\")) full += L"\\";
        full += entry.name;
    }
    if (entry.is_dir && !entry.change_record_only)
        tooltip = pulse::path::KnownFolderDisplayName(full, tooltip);
    const size_t name_length = tooltip.size();
    if (context.is_cloud_path && context.is_cloud_path(full)) {
        const uint64_t modified = (static_cast<uint64_t>(entry.mtime.dwHighDateTime) << 32) | entry.mtime.dwLowDateTime;
        tooltip += L"  " + l10n::Get(CloudStatusLabel(entry.attrs,
            fs::CloudSyncProbe::Instance().Lookup(full, modified)));
    }
    // Narrow panes drop columns; keep their facts reachable on hover.
    if (context.mode == ViewMode::Details) {
        using K = MainRenderer::ColumnKind;
        const uint32_t shown = renderer.PaintedColumnMask(context.pane);
        auto hidden = [&](K kind) { return shown && !(shown & (1u << static_cast<uint32_t>(kind))); };
        std::wstring view_kind;
        model::ParsePulsePath(context.directory, &view_kind, nullptr);
        const bool search = view_kind == L"search";
        if (context.flat_root) {
            const auto relative = pulse::path::RelativeParentPath(*context.flat_root, full);
            if (!relative.empty()) tooltip.append(L"  ").append(relative);
        }
        if (search && hidden(K::Path) && !full.empty()) {
            const size_t slash = full.find_last_of(L'\\');
            if (slash != std::wstring::npos && slash > 0)
                tooltip += L"  " + full.substr(0, slash);
        }
        if (hidden(K::Date) && (entry.mtime.dwHighDateTime || entry.mtime.dwLowDateTime))
            tooltip += L"  " + l10n::Get(l10n::StringId::ColumnModified) + L" " +
                       pulse::format::LocalFileTime(entry.mtime);
        if (entry.drive_type != DRIVE_UNKNOWN)
            tooltip += L"  " + pulse::format::DriveTypeText(entry.drive_type);
    }
    if (context.places) {
        if (const auto* indices = context.places->TagIndicesForPath(full); indices && !indices->empty()) {
            tooltip += l10n::Get(l10n::StringId::TooltipTags);
            bool first = true;
            for (int index : *indices) {
                if (index < 0 || index >= static_cast<int>(context.places->tags.size())) continue;
                if (!first) tooltip += L"、";
                tooltip += context.places->tags[static_cast<size_t>(index)].name;
                first = false;
            }
        }
        if (const auto* starred = context.places->FindStarred(full); starred && !starred->badge.empty()) {
            tooltip += l10n::Get(l10n::StringId::TooltipBadge) + starred->badge;
        }
    }
    if (tooltip.size() != name_length) return tooltip;
    // Ordinary rows without full_path are drawn from the displayed parent path.
    const std::wstring truncation_key = full.empty() ? entry.name :
        (entry.full_path.empty() ? pulse::path::FriendlyPathText(full) : full);
    if (!renderer.NameWasTruncated(truncation_key, context.pane)) return {};
    return tooltip;
}

} // namespace pulse::ui

// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "home_catalog.h"
#include "app_model.h"
#include "places.h"
#include "../model/drive_labels.h"
#include "../common/drive_display_name.h"
#include "../common/localization.h"
#include "../common/text_format.h"
#include "../ipc/shell_query_client.h"
#include "../fs/shell_namespace.h"
#include "../fs/drive_kind.h"
#include <shlobj.h>
#include <set>
#include <thread>
#include <utility>

namespace pulse::app {
namespace {
using DriveCapacity = std::pair<uint64_t, uint64_t>;

std::optional<DriveCapacity> ReadDriveMetadata(ui::HomeCardView& card, UINT type) {
    using I = l10n::StringId;
    wchar_t name[MAX_PATH + 1]{};
    if (card.group == 2) {
        if (const auto label = path::ReadMappedDriveLabel(card.path))
            card.label = model::DriveDisplayName(card.path, *label);
        else {
            ipc::ShellQueryRequest request;
            request.kind = ipc::ShellQueryKind::DisplayName;
            request.path = card.path;
            ipc::ShellQueryResult result;
            if (ipc::QueryShell(request, result) && SUCCEEDED(result.error) && !result.text.empty())
                card.label = std::move(result.text);
        }
    } else {
        const BOOL volume = GetVolumeInformationW(card.path.c_str(), name, MAX_PATH,
            nullptr, nullptr, nullptr, nullptr, 0);
        if (!volume && fs::DriveHasNoMedia(type, GetLastError())) return std::nullopt;
        card.label = model::DriveDisplayName(card.path,
            volume && name[0] ? std::wstring_view(name) : format::DriveTypeText(type));
    }
    ULARGE_INTEGER available{}, total{}, free{};
    const BOOL got_capacity = GetDiskFreeSpaceExW(card.path.c_str(), &available, &total, &free);
    if (!got_capacity && fs::DriveHasNoMedia(type, GetLastError())) return std::nullopt;
    if (got_capacity && total.QuadPart) {
        card.used_ratio = static_cast<float>(static_cast<double>(total.QuadPart - std::min(total.QuadPart, free.QuadPart)) / static_cast<double>(total.QuadPart));
        wchar_t capacity[160]{};
        swprintf_s(capacity, l10n::Get(I::HomeDriveSpaceFormat).c_str(),
            format::ByteSize(free.QuadPart).c_str(), format::ByteSize(total.QuadPart).c_str());
        card.detail = capacity;
        return DriveCapacity{total.QuadPart, std::min(total.QuadPart, available.QuadPart)};
    }
    card.detail = l10n::Get(I::HomeCapacityUnavailable);
    return DriveCapacity{};
}
}
void HomeCatalog::State::RebuildQuickAccess() {
    visible_quick_access_cards.clear();
    const auto append_builtin = [&](size_t index) {
        const auto& card = quick_access_cards[index];
        if ((quick_access.hidden & (1u << index)) || card.path.empty()) return false;
        visible_quick_access_cards.push_back(card);
        return true;
    };
    const auto path_order = [](const std::wstring& a, const std::wstring& b) {
        return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_LESS_THAN;
    };
    std::set<std::wstring, decltype(path_order)> seen(path_order);
    for (const int bit : model::kHomeQuickAccessFolderBits) {
        if (append_builtin(bit))
            seen.insert(model::NormalizeHomeQuickAccessFolder(quick_access_cards[bit].path));
    }
    for (const auto& folder : quick_access.folders) {
        const auto normalized = model::NormalizeHomeQuickAccessFolder(folder);
        if (normalized.empty() || !seen.insert(normalized).second) continue;
        const auto slash = normalized.find_last_of(L'\\');
        const auto label = slash != std::wstring::npos && slash + 1 < normalized.size()
            ? normalized.substr(slash + 1) : normalized;
        visible_quick_access_cards.push_back({label, {}, normalized, L"\xE8B7", 0, -1.0f, normalized});
    }
    for (const int bit : model::kHomeQuickAccessSystemBits) append_builtin(bit);
}

void HomeCatalog::State::UpdateQuickAccessPrefs(const model::HomeQuickAccessPrefs& prefs) {
    if (quick_access == prefs) return;
    quick_access = prefs;
    RebuildQuickAccess();
    updated = true;
}

void HomeCatalog::SetQuickAccessPrefs(const model::HomeQuickAccessPrefs& prefs) {
    std::lock_guard lock(state_->mutex);
    state_->UpdateQuickAccessPrefs(prefs);
}

void HomeCatalog::Refresh(const model::HomeQuickAccessPrefs& prefs) {
    auto state = state_;
    {
        std::lock_guard lock(state->mutex);
        ++state->generation;
        state->UpdateQuickAccessPrefs(prefs);
        state->updated = true;
        if (state->loading) return;
        state->loading = true;
    }
    std::thread([state] {
        for (;;) {
            uint64_t generation = 0;
            {
                std::lock_guard lock(state->mutex);
                generation = state->generation;
            }
            const auto current = [&] {
                std::lock_guard lock(state->mutex);
                return state->generation == generation;
            };
            using I = l10n::StringId;
            DWORD previous_error_mode = 0;
            const bool error_mode_changed = SetThreadErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX, &previous_error_mode) != FALSE;
            std::vector<ui::HomeCardView> cards;
            std::array<ui::HomeCardView, model::kHomeQuickAccessItemCount> quick_access_cards;
            std::unordered_map<std::wstring, std::pair<uint64_t, uint64_t>> drive_capacity;
            DWORD drives_without_media = 0;
            const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            const struct { const KNOWNFOLDERID* id; I label; const wchar_t* glyph; int bit; } libraries[] = {
                {&FOLDERID_Desktop, I::Desktop, L"\xE7F4", 0},
                {&FOLDERID_Documents, I::KnownFolderDocuments, L"\xE8A5", 8},
                {&FOLDERID_Pictures, I::KnownFolderPictures, L"\xEB9F", 1},
                {&FOLDERID_Music, I::KnownFolderMusic, L"\xE8D6", 9},
                {&FOLDERID_Videos, I::KnownFolderVideos, L"\xE714", 2},
                {&FOLDERID_Downloads, I::Downloads, L"\xE896", 3}
            };
            for (size_t i = 0; i < std::size(libraries); ++i) {
                const auto& library = libraries[i];
                PWSTR path = nullptr;
                if (SUCCEEDED(SHGetKnownFolderPath(*library.id, KF_FLAG_DONT_VERIFY, nullptr, &path))) {
                    ui::HomeCardView card;
                    card.label = l10n::Get(library.label);
                    card.path = path;
                    card.glyph = library.glyph;
                    card.shell_icon_path = card.path;
                    quick_access_cards[library.bit] = std::move(card);
                }
                CoTaskMemFree(path);
            }
            ui::HomeCardView recycle;
            recycle.label = l10n::Get(I::RecycleBin);
            recycle.path = MakeRecyclePath();
            recycle.glyph = L"\xE75C";
            recycle.shell_icon_path = L"::{645FF040-5081-101B-9F08-00AA002F954E}";
            quick_access_cards[4] = std::move(recycle);
            size_t special_index = 5;
            for (const auto& entry : {std::pair{fs::kLibrariesPath, I::ShellLibraries},
                    std::pair{fs::kControlPanelPath, I::ShellControlPanel},
                    std::pair{fs::kApplicationsPath, I::ShellApplications}}) {
                ui::HomeCardView card;
                card.path = entry.first;
                card.label = l10n::Get(entry.second);
                card.glyph = entry.second == I::ShellLibraries ? L"\xE8F1" :
                    entry.second == I::ShellControlPanel ? L"\xE713" : L"\xE71D";
                quick_access_cards[special_index++] = std::move(card);
            }
            const DWORD drives = GetLogicalDrives();
            for (int i = 0; i < 26; ++i) {
                if (!current()) break;
                if (!(drives & (1u << i))) continue;
                const wchar_t root[] = {static_cast<wchar_t>(L'A' + i), L':', L'\\', 0};
                const UINT type = fs::IsRemoteLikeDrive(root) ? DRIVE_REMOTE : GetDriveTypeW(root);
                if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE && type != DRIVE_CDROM && type != DRIVE_REMOTE) continue;
                ui::HomeCardView card;
                card.path = root;
                card.group = type == DRIVE_REMOTE ? 2 : 1;
                card.glyph = L"\xE7F1";
                card.label = std::wstring(root, 2);
                if (type != DRIVE_REMOTE) {
                    const auto capacity = ReadDriveMetadata(card, type);
                    if (!capacity) {
                        drives_without_media |= 1u << i;
                        continue;
                    }
                    drive_capacity[card.path] = *capacity;
                } else card.detail = l10n::Get(I::HomeLoading);
                cards.push_back(std::move(card));
            }
            // Publish local content before contacting network providers, which may be slow or offline.
            bool published_locations = false;
            const auto publish = [&](bool complete) {
                std::lock_guard lock(state->mutex);
                if (state->generation != generation) return false;
                state->cards = cards;
                if (!published_locations) {
                    state->quick_access_cards = std::move(quick_access_cards);
                    state->RebuildQuickAccess();
                    published_locations = true;
                }
                state->drive_capacity = drive_capacity;
                state->drives_without_media = drives_without_media;
                for (auto& card : state->cards) {
                    for (const auto& [root, label] : state->label_updates) {
                        if (path::EqualInsensitive(path::StripExtendedPathPrefix(card.path), root))
                            card.label = model::DriveDisplayName(root, label);
                    }
                }
                if (complete) {
                    state->loading = false;
                    state->label_updates.clear();
                }
                state->updated = true;
                return true;
            };
            publish(false);
            for (auto& card : cards) {
                if (!current()) break;
                if (card.group != 2) continue;
                drive_capacity[card.path] = ReadDriveMetadata(card, DRIVE_REMOTE).value_or(DriveCapacity{});
                publish(false);
            }
            if (SUCCEEDED(com)) CoUninitialize();
            if (error_mode_changed) SetThreadErrorMode(previous_error_mode, nullptr);
            if (publish(true)) break;
        }
    }).detach();
}
void HomeCatalog::UpdateDriveLabel(const std::wstring& root, const std::wstring& label) {
    const auto plain = path::StripExtendedPathPrefix(root).substr(0, 2) + L"\\";
    std::lock_guard lock(state_->mutex);
    if (state_->loading) state_->label_updates[plain] = label;
    for (auto& card : state_->cards) {
        if (path::EqualInsensitive(path::StripExtendedPathPrefix(card.path), plain))
            card.label = model::DriveDisplayName(root, label);
    }
    state_->updated = true;
}
bool HomeCatalog::ConsumeUpdate() {
    std::lock_guard lock(state_->mutex);
    return std::exchange(state_->updated, false);
}
bool HomeCatalog::Loading() const {
    std::lock_guard lock(state_->mutex);
    return state_->loading;
}
void HomeCatalog::FillDriveLabels(SidebarModel& sidebar) const {
    std::lock_guard lock(state_->mutex);
    // Keep published drive metadata usable while a newer refresh waits on network I/O.
    for (auto& drive : sidebar.drives) {
        const wchar_t letter = drive.is_drive ? fs::DriveLetterOf(drive.path) : 0;
        drive.drive_without_media = letter && (state_->drives_without_media & (1u << (letter - L'A')));
        for (const auto& card : state_->cards) {
            if (card.group != 0 && path::EqualInsensitive(
                    path::StripExtendedPathPrefix(drive.path), card.path)) {
                drive.label = card.label;
                const auto capacity = state_->drive_capacity.find(card.path);
                if (capacity != state_->drive_capacity.end()) {
                    const auto [total, free] = capacity->second;
                    const uint64_t used = total - free;
                    drive.detail = total ? format::ByteSize(used, false, format::ByteSizeStyle::Compact) +
                        L" / " + format::ByteSize(total, false, format::ByteSizeStyle::Compact)
                        : l10n::Get(l10n::StringId::HomeCapacityUnavailable);
                    drive.used_ratio = total ? static_cast<float>(static_cast<double>(used) / total) : -1.0f;
                    drive.danger = total && static_cast<double>(free) / total < 0.10;
                }
                break;
            }
        }
    }
}
void HomeCatalog::Fill(ui::PaneViewModel& pane, const model::PlacesCatalog* places) const {
    if (!pane.is_home) return;
    std::lock_guard lock(state_->mutex);
    pane.home_cards = state_->visible_quick_access_cards;
    pane.home_cards.insert(pane.home_cards.end(), state_->cards.begin(), state_->cards.end());
    pane.home_loading = state_->loading || pane.loading;
    if (places) {
        for (const auto& place : places->networks) {
            if (place.unc.empty()) continue;
            const bool exists = std::any_of(pane.home_cards.begin(), pane.home_cards.end(),
                [&](const auto& card) { return _wcsicmp(card.path.c_str(), place.unc.c_str()) == 0; });
            if (!exists) pane.home_cards.push_back({place.name.empty() ? place.unc : place.name,
                place.unc, place.unc, L"\xE968", 2});
        }
    }
}
}

// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "duplicate_scan.h"
#include "app_internal.h"
#include "../fs/fs_enum.h"
#include "../common/localization.h"
#include "../common/text_format.h"

#include <cmath>
#include <thread>

namespace pulse {

static void RefreshDuplicateGroupViews(AppState& s) {
    auto snapshot = std::make_shared<ui::DuplicateGroupList>();
    const auto& groups = s.duplicateScan.groups;
    snapshot->reserve(groups.size());
    for (const auto& group : groups) {
        auto& view = snapshot->emplace_back();
        wchar_t title[128]{};
        swprintf_s(title, l10n::Get(l10n::StringId::DupGroupFormat).c_str(),
            format::ByteSize(group.size).c_str(), static_cast<int>(group.files.size()));
        view.title = title;
        view.files.reserve(group.files.size());
        for (size_t f = 0; f < group.files.size(); ++f) {
            const auto& file = group.files[f];
            const FILETIME time{static_cast<DWORD>(file.modified), static_cast<DWORD>(file.modified >> 32)};
            view.files.push_back({file.name, file.path, file.path + L"  " + format::LocalFileTime(time),
                f == group.keep_index});
        }
    }
    s.dup_view_cache = std::move(snapshot);
    s.dup_view_epoch = s.duplicateScan.result_epoch;
    s.dup_view_language = s.appPrefs.language;
}

void PopulateDuplicateSettings(AppState& s, ui::WindowViewModel& vm) {
    const auto& scan = s.duplicateScan;
    vm.dup_scope = static_cast<int>(scan.scope);
    vm.dup_skip_small_files = scan.skip_small_files;
    vm.dup_folder = scan.folder_path;
    vm.dup_min_size = scan.minimum_file_bytes <= 1024 ? 0
        : scan.minimum_file_bytes <= 1024ull * 1024ull ? 1 : 2;
    vm.dup_scanning = scan.scanning;
    vm.dup_hint = l10n::Get(l10n::StringId::DupHint);
    const auto& volumes = s.dup_volume_cache;
    vm.dup_drives.reserve(volumes.size());
    auto selected_drive = app::DuplicateScanSession::NormalizeDriveRoot(scan.drive_root);
    for (const auto& volume : volumes) {
        if (volume.mount_point.empty()) continue;
        auto& row = vm.dup_drives.emplace_back();
        row.root = app::DuplicateScanSession::NormalizeDriveRoot(volume.mount_point);
        if (vm.dup_drives.size() == 1 && selected_drive.empty()) selected_drive = row.root;
        row.label = row.root.substr(0, 2);
        if (!volume.label.empty()) row.label += L" " + volume.label;
        row.selected = CompareStringOrdinal(row.root.c_str(), -1, selected_drive.c_str(), -1, TRUE) == CSTR_EQUAL;
    }
    vm.dup_can_scan = scan.scope == app::DuplicateScanScope::Folder ||
        !app::DuplicateScanSession::ResolveRoots(scan.scope, scan.folder_path,
            scan.drive_root.empty() ? selected_drive : scan.drive_root, volumes).empty();
    vm.dup_show_progress = scan.scanning;
    vm.dup_progress_indeterminate =
        scan.phase == index::ContentSearchPhase::Enumerating ||
        scan.total_files == 0;
    vm.dup_progress_value = scan.total_files
        ? static_cast<float>(scan.scanned_files) /
          static_cast<float>(scan.total_files)
        : 0.0f;
    vm.dup_animation = static_cast<float>(
        std::fmod(static_cast<double>(GetTickCount64()), 1952.0) / 1952.0);
    std::wstring root_label = scan.current_root;
    if (root_label.size() >= 2 && root_label[1] == L':')
        root_label = root_label.substr(0, 2);
    if (root_label.empty() && scan.scope == app::DuplicateScanScope::Drive)
        root_label = scan.drive_root.substr(0, 2);
    wchar_t status[192]{};
    if (scan.phase == index::ContentSearchPhase::Hashing &&
        scan.total_files) {
        swprintf_s(status, l10n::Get(l10n::StringId::DupHashingFormat).c_str(),
                   format::GroupedInt(scan.scanned_files).c_str(),
                   format::GroupedInt(scan.total_files).c_str());
    } else {
        swprintf_s(status, l10n::Get(l10n::StringId::DupListingFormat).c_str(),
                   root_label.empty() ? L"—" : root_label.c_str(),
                   format::GroupedInt(scan.scanned_files).c_str());
    }
    vm.dup_status = status;
    const auto files_per_second = format::GroupedInt(static_cast<uint64_t>(scan.files_per_second + 0.5));
    wchar_t speed[128]{};
    if (scan.phase == index::ContentSearchPhase::Hashing) {
        wchar_t mb[32]{};
        swprintf_s(mb, L"%.1f", scan.megabytes_per_second);
        swprintf_s(speed, l10n::Get(l10n::StringId::DupHashSpeedFormat).c_str(), mb, files_per_second.c_str());
    } else {
        swprintf_s(speed, l10n::Get(l10n::StringId::DupFilesPerSecFormat).c_str(), files_per_second.c_str());
    }
    vm.dup_speed = speed;
    vm.dup_empty.clear();
    if (scan.scanning && !scan.groups.empty()) {
        vm.dup_empty = l10n::Pick(L"扫描中，分组尚未完成。", L"Scanning. Groups may still change.");
    } else if (scan.completed) {
        if (scan.error == ERROR_CANCELLED) {
            vm.dup_empty = l10n::Pick(L"扫描已取消，分组可能不完整。请重新扫描后再回收。",
                L"Scan cancelled. Groups may be incomplete. Scan again to recycle files.");
        } else if (scan.error != ERROR_SUCCESS) {
            wchar_t error[64]{};
            swprintf_s(error, l10n::Get(l10n::StringId::ErrorCodeFormat).c_str(),
                       scan.error);
            vm.dup_empty = std::wstring(error) + l10n::Pick(L"。扫描未完成，请重新扫描后再回收。",
                L". Scan incomplete. Scan again to recycle files.");
        } else if (scan.truncated) {
            vm.dup_empty = l10n::Pick(L"已达扫描上限，结果已截断。未完成的分组已排除。",
                L"Scan limit reached. Results are truncated. Incomplete groups were excluded.");
        } else if (scan.groups.empty()) {
            vm.dup_empty = l10n::Get(l10n::StringId::DupNoResults);
        }
    }
    if (scan.skipped_cloud) {
        if (!vm.dup_empty.empty()) vm.dup_empty += L" ";
        vm.dup_empty += l10n::Pick(L"已跳过 ", L"Skipped ");
        vm.dup_empty += format::GroupedInt(scan.skipped_cloud);
        vm.dup_empty += l10n::Pick(L" 个未下载的云端项目。",
            scan.skipped_cloud == 1 ? L" online-only item." : L" online-only items.");
    }
    if (!s.dup_view_cache || s.dup_view_epoch != scan.result_epoch ||
        s.dup_view_language != s.appPrefs.language) {
        RefreshDuplicateGroupViews(s);
    }
    vm.dup_groups = s.dup_view_cache;
    vm.dup_result_epoch = scan.result_epoch;
    vm.dup_can_recycle = scan.CanRecycle();
    const size_t extras = vm.dup_can_recycle ? scan.ExtraCount() : 0;
    vm.dup_show_delete_all = extras > 0;
    if (extras) vm.dup_delete_all = std::wstring(l10n::Pick(L"回收全部多余副本", L"Recycle all extras")) +
        L" (" + format::GroupedInt(extras) + L")…";
}

void PersistDuplicateScanPrefs(AppState& s) {
    s.appPrefs.duplicate_scan_scope = static_cast<int>(s.duplicateScan.scope);
    s.appPrefs.duplicate_scan_folder = s.duplicateScan.folder_path;
    s.appPrefs.duplicate_scan_drive = s.duplicateScan.drive_root;
    s.appPrefs.ScheduleSave(GetTickCount64());
}

void RequestDuplicateVolumeCache(AppState& s, bool force) {
    if (!s.hwnd || !s.dup_volumes_mailbox || s.dup_volume_cache_pending) return;
    if (!force && s.dup_volume_cache_tick != 0 &&
        GetTickCount64() - s.dup_volume_cache_tick <= 2000)
        return;
    s.dup_volume_cache_pending = true;
    const auto mailbox = s.dup_volumes_mailbox;
    std::thread([mailbox] {
        index::IndexConfig config;
        mailbox->Publish(index::EnumerateLocalVolumes(config));
    }).detach();
}

void ApplyDuplicateVolumeCache(AppState& s, std::vector<index::VolumeInfo> volumes) {
    s.dup_volume_cache = std::move(volumes);
    s.dup_volume_cache_tick = GetTickCount64();
    s.dup_volume_cache_pending = false;
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

void StartDuplicateScan(AppState& s) {
    auto& session = s.duplicateScan;
    if (session.scanning) return;
    if (session.scope == app::DuplicateScanScope::AllFixed && s.dup_volume_cache.empty()) {
        RequestDuplicateVolumeCache(s, true);
        return;
    }
    const auto& volumes = s.dup_volume_cache;
    if (session.scope == app::DuplicateScanScope::Folder && session.folder_path.empty()) {
        std::wstring path;
        if (!PickFolder(s.hwnd, path, l10n::Get(l10n::StringId::DupFolderPlaceholder).c_str()))
            return;
        session.folder_path = std::move(path);
    }
    if (session.scope == app::DuplicateScanScope::Drive && session.drive_root.empty()) {
        for (const auto& volume : volumes) {
            if (volume.mount_point.empty()) continue;
            session.drive_root = app::DuplicateScanSession::NormalizeDriveRoot(volume.mount_point);
            break;
        }
    }
    auto roots = app::DuplicateScanSession::ResolveRoots(
        session.scope, session.folder_path, session.drive_root, volumes);
    if (roots.empty()) return;
    PersistDuplicateScanPrefs(s);
    session.ResetResults();
    session.generation += 1;
    session.scanning = true;
    index::ContentSearchRequest request;
    request.generation = session.generation;
    request.mode = index::ContentSearchMode::Duplicates;
    request.maximum_hits = 10000;
    request.roots = roots;
    request.root = roots.front();
    request.recursive = true;
    request.skip_system_locations = session.scope != app::DuplicateScanScope::Folder;
    request.minimum_file_bytes = session.MinimumFileBytes();
    s.duplicateSearch.SearchAsync(std::move(request));
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

void CancelDuplicateScan(AppState& s) {
    auto& session = s.duplicateScan;
    if (!session.scanning) return;
    s.duplicateSearch.Cancel();
    ++session.generation;
    session.scanning = false;
    session.completed = true;
    session.error = ERROR_CANCELLED;
    ++session.result_epoch;
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

static void SubmitDuplicateRecycle(AppState& s, size_t group) {
    ops::OpRequest req;
    req.duplicate_batch = s.duplicateScan.PrepareRecycle(group);
    if (!req.duplicate_batch) return;
    req.type = ops::OpType::RecycleDelete;
    req.delete_origin = ops::DeleteOrigin::Duplicates;
    for (const auto& set : req.duplicate_batch->groups)
        for (const auto& file : set.extras) req.sources.push_back(file.path);
    s.ops.Submit(std::move(req));
}

void RecycleDuplicateGroup(AppState& s, size_t group) {
    if (group < s.duplicateScan.groups.size()) SubmitDuplicateRecycle(s, group);
}

void RecycleAllDuplicateExtras(AppState& s) {
    SubmitDuplicateRecycle(s, SIZE_MAX);
}

void OpenDuplicateLocation(AppState& s, size_t group, size_t file) {
    if (group >= s.duplicateScan.groups.size()) return;
    const auto& files = s.duplicateScan.groups[group].files;
    if (file >= files.size()) return;
    ResolvedOpenTarget target;
    target.file_path = fs::NormalizePath(files[file].path);
    target.folder = fs::ParentPath(target.file_path);
    const size_t slash = target.file_path.find_last_of(L"\\/");
    target.file_leaf = slash == std::wstring::npos
        ? target.file_path : target.file_path.substr(slash + 1);
    if (target.folder.empty() || target.file_leaf.empty()) return;
    NavigateTo(s, target.folder);
    SelectLaunchedFile(s, target);
}

} // namespace pulse

// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "duplicate_scan.h"
#include "duplicate_batch_builder.h"

#include <algorithm>
#include <unordered_map>

namespace pulse::app {

uint64_t DuplicateScanSession::DefaultMinimumBytes(DuplicateScanScope scope) noexcept {
    return scope == DuplicateScanScope::Folder ? 1024ull : 1024ull * 1024ull;
}

std::wstring DuplicateScanSession::NormalizeDriveRoot(std::wstring root) {
    if (root.size() >= 2 && root[1] == L':') {
        wchar_t letter = root[0];
        if (letter >= L'a' && letter <= L'z')
            letter = static_cast<wchar_t>(letter - L'a' + L'A');
        root.assign(1, letter);
        root += L":\\";
    }
    return root;
}

std::vector<std::wstring> DuplicateScanSession::ResolveRoots(
    DuplicateScanScope scope, const std::wstring& folder, const std::wstring& drive,
    const std::vector<index::VolumeInfo>& volumes) {
    std::vector<std::wstring> roots;
    if (scope == DuplicateScanScope::Folder) {
        if (!folder.empty()) roots.push_back(folder);
        return roots;
    }
    if (scope == DuplicateScanScope::Drive) {
        const std::wstring root = NormalizeDriveRoot(drive);
        if (!root.empty()) roots.push_back(root);
        return roots;
    }
    for (const auto& volume : volumes) {
        if (volume.kind != index::VolumeKind::Fixed || volume.mount_point.empty()) continue;
        roots.push_back(NormalizeDriveRoot(volume.mount_point));
    }
    return roots;
}

void DuplicateScanSession::ResultsChanged() {
    ++result_epoch;
    if (auto batch = pending_recycle_.lock()) batch->revoked = true;
    pending_recycle_.reset();
}

void DuplicateScanSession::ResetResults() {
    ResultsChanged();
    scanning = false;
    completed = false;
    truncated = false;
    error = ERROR_SUCCESS;
    phase = index::ContentSearchPhase::Enumerating;
    scanned_files = 0;
    total_files = 0;
    scanned_bytes = 0;
    skipped_cloud = 0;
    current_root.clear();
    files_per_second = 0;
    megabytes_per_second = 0;
    groups.clear();
    pending_groups_.clear();
    group_indices_.clear();
    ignored_groups_.clear();
    speed_tick_ = {};
    speed_files_ = 0;
    speed_bytes_ = 0;
}

void DuplicateScanSession::UpdateSpeed(const index::ContentSearchProgress& progress) {
    const auto now = std::chrono::steady_clock::now();
    if (speed_tick_.time_since_epoch().count() == 0 || phase != progress.phase) {
        speed_tick_ = now;
        speed_files_ = progress.scanned_files;
        speed_bytes_ = progress.scanned_bytes;
        if (phase != progress.phase) {
            files_per_second = 0;
            megabytes_per_second = 0;
        }
        return;
    }
    const double elapsed = std::chrono::duration<double>(now - speed_tick_).count();
    if (elapsed < 0.35) return;
    const double files = static_cast<double>(progress.scanned_files - speed_files_) / elapsed;
    const double megabytes =
        static_cast<double>(progress.scanned_bytes - speed_bytes_) / elapsed / (1024.0 * 1024.0);
    const double alpha = (std::min)(1.0, elapsed);
    files_per_second = files_per_second * (1.0 - 0.55 * alpha) + files * (0.55 * alpha);
    megabytes_per_second =
        megabytes_per_second * (1.0 - 0.55 * alpha) + megabytes * (0.55 * alpha);
    speed_tick_ = now;
    speed_files_ = progress.scanned_files;
    speed_bytes_ = progress.scanned_bytes;
}

void DuplicateScanSession::RebuildGroupIndex() {
    group_indices_.clear();
    group_indices_.reserve(groups.size());
    for (size_t index = 0; index < groups.size(); ++index)
        group_indices_[groups[index].id] = index;
}

void DuplicateScanSession::SortGroups() {
    std::sort(groups.begin(), groups.end(),
              [](const DuplicateGroup& left, const DuplicateGroup& right) {
                  if (left.size != right.size) return left.size > right.size;
                  return left.files.size() > right.files.size();
              });
    RebuildGroupIndex();
}

void DuplicateScanSession::AppendHits(const std::vector<index::ContentHit>& hits) {
    const auto existing = groups.size();
    std::unordered_map<size_t, size_t> previous_sizes;
    const auto make_file = [](const index::ContentHit& hit) {
        return DuplicateFile{hit.path, hit.name.empty() ? hit.path : hit.name,
                             hit.size, hit.modified, hit.duplicate};
    };
    for (size_t first = 0, end = 0; first < hits.size(); first = end) {
        const auto id = hits[first].group;
        end = first + 1;
        while (end < hits.size() && hits[end].group == id) ++end;
        if (!id || ignored_groups_.contains(id)) continue;

        auto visible = group_indices_.find(id);
        if (visible == group_indices_.end()) {
            auto pending = pending_groups_.find(id);
            if (end == first + 1 && pending == pending_groups_.end()) {
                pending_groups_.emplace(id, make_file(hits[first]));
                continue;
            }
            auto& group = groups.emplace_back();
            group.id = id;
            group.size = hits[first].size;
            group.files.reserve(end - first + (pending != pending_groups_.end() ? 1 : 0));
            if (pending != pending_groups_.end()) {
                group.files.push_back(std::move(pending->second));
                pending_groups_.erase(pending);
            }
            visible = group_indices_.emplace(id, groups.size() - 1).first;
        }
        const auto index = visible->second;
        auto& files = groups[index].files;
        if (index < existing) previous_sizes.try_emplace(index, files.size());
        for (size_t i = first; i < end; ++i) files.push_back(make_file(hits[i]));
    }

    const auto newer_first = [](const DuplicateFile& left, const DuplicateFile& right) {
        if (left.modified != right.modified) return left.modified > right.modified;
        return left.path < right.path;
    };
    for (size_t i = existing; i < groups.size(); ++i) {
        auto& files = groups[i].files;
        std::sort(files.begin(), files.end(), newer_first);
    }
    for (const auto& [i, sorted] : previous_sizes) {
        auto& group = groups[i];
        auto& files = group.files;
        const auto kept = group.keep_index < sorted ? files[group.keep_index].path : std::wstring{};
        auto middle = files.begin() + static_cast<std::ptrdiff_t>(sorted);
        std::sort(middle, files.end(), newer_first);
        std::inplace_merge(files.begin(), middle, files.end(), newer_first);
        const auto found = std::find_if(files.begin(), files.end(), [&](const auto& file) { return file.path == kept; });
        group.keep_index = found == files.end() ? 0 : static_cast<size_t>(found - files.begin());
    }
    if (groups.size() != existing || !previous_sizes.empty()) ResultsChanged();
}

void DuplicateScanSession::ApplyUpdate(const index::ContentSearchProgress& progress,
                                       const std::vector<index::ContentHit>& hits) {
    if (progress.generation != generation) return;
    UpdateSpeed(progress);
    phase = progress.phase;
    scanned_files = progress.scanned_files;
    total_files = progress.total_files;
    scanned_bytes = progress.scanned_bytes;
    skipped_cloud = progress.skipped_cloud;
    current_root = progress.current_root;
    truncated = progress.truncated;
    error = progress.error;
    if (!hits.empty()) {
        AppendHits(hits);
    }
    if (progress.done) {
        scanning = false;
        completed = true;
        SortGroups();
        ResultsChanged();
    }
}

void DuplicateScanSession::SetKeep(size_t group, size_t file) {
    if (group >= groups.size() || file >= groups[group].files.size()) return;
    if (groups[group].keep_index == file) return;
    groups[group].keep_index = file;
    ResultsChanged();
}

void DuplicateScanSession::IgnoreGroup(size_t group) {
    if (group >= groups.size()) return;
    const uint32_t id = groups[group].id;
    ignored_groups_.insert(id);
    pending_groups_.erase(id);
    groups.erase(groups.begin() + static_cast<std::ptrdiff_t>(group));
    RebuildGroupIndex();
    ResultsChanged();
}

std::shared_ptr<const ops::DuplicateBatch> DuplicateScanSession::PrepareRecycle(size_t group) {
    if (!CanRecycle() || !pending_recycle_.expired()) return {};
    std::span<const DuplicateGroup> selection(groups);
    if (group != SIZE_MAX) {
        if (group >= groups.size()) return {};
        selection = selection.subspan(group, 1);
    }
    auto batch = BuildDuplicateBatch(selection);
    if (batch) pending_recycle_ = batch;
    return batch;
}

std::vector<std::wstring> DuplicateScanSession::FilesToDelete(size_t group) const {
    std::vector<std::wstring> paths;
    if (group >= groups.size()) return paths;
    const auto& item = groups[group];
    paths.reserve(item.files.size());
    for (size_t i = 0; i < item.files.size(); ++i) {
        if (i == item.keep_index) continue;
        paths.push_back(item.files[i].path);
    }
    return paths;
}

std::vector<std::wstring> DuplicateScanSession::AllFilesToDelete() const {
    std::vector<std::wstring> paths;
    for (size_t i = 0; i < groups.size(); ++i) {
        auto extra = FilesToDelete(i);
        paths.insert(paths.end(), extra.begin(), extra.end());
    }
    return paths;
}

void DuplicateScanSession::RemoveDeleted(const std::vector<std::wstring>& paths) {
    if (paths.empty() || (groups.empty() && pending_groups_.empty())) return;
    // The deletion result preserves the submitted spelling. A case-sensitive
    // folder may have a second, untouched member differing only in case.
    std::unordered_set<std::wstring_view> removed;
    removed.reserve(paths.size());
    removed.insert(paths.begin(), paths.end());
    std::erase_if(pending_groups_, [&](const auto& entry) { return removed.contains(entry.second.path); });
    bool changed = false;
    for (auto& group : groups) {
        const size_t kept = group.keep_index;
        size_t retained = 0;
        group.keep_index = 0;
        for (size_t i = 0; i < group.files.size(); ++i) {
            auto& file = group.files[i];
            if (removed.contains(file.path)) continue;
            if (i == kept) group.keep_index = retained;
            if (i != retained) group.files[retained] = std::move(file);
            ++retained;
        }
        if (retained == group.files.size()) continue;
        group.files.resize(retained);
        if (retained == 1) pending_groups_[group.id] = std::move(group.files.front());
        changed = true;
    }
    if (!changed) return;
    ResultsChanged();
    std::erase_if(groups, [](const DuplicateGroup& group) { return group.files.size() < 2; });
    SortGroups();
}

size_t DuplicateScanSession::ExtraCount() const {
    size_t count = 0;
    for (const auto& group : groups) {
        if (group.files.size() > 1) count += group.files.size() - 1;
    }
    return count;
}

} // namespace pulse::app

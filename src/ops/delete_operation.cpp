// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "delete_operation.h"
#include "duplicate_recycle.h"
#include "operation_elevation_adapter.h"
#include "produced_undo.h"
#include "../fs/fs_recycle.h"
#include "../fs/drive_kind.h"
#include "../ipc/shell_client.h"
#include "../ipc/delete_plan_protocol.h"
#include "../common/localization.h"
#include "../common/path_utils.h"
#include "../common/file_operation_error.h"
#include <winnetwk.h>
#include <shellapi.h>
#include <algorithm>
#include <chrono>
#include <set>
#include <unordered_map>
#include <utility>

namespace pulse::ops {
namespace {
using SourcePathIndex = std::unordered_map<std::wstring_view, size_t>;

SourcePathIndex IndexSourcePaths(const std::vector<std::wstring>& paths) {
    SourcePathIndex index;
    index.reserve(paths.size());
    // Exact path spelling and first occurrence match identity admission.
    for (size_t i = 0; i < paths.size(); ++i) index.try_emplace(paths[i], i);
    return index;
}

std::unordered_map<std::wstring, size_t> IndexNormalizedPaths(const std::vector<std::wstring>& paths) {
    // Case-distinct files can coexist in a case-sensitive directory.
    std::unordered_map<std::wstring, size_t> index;
    index.reserve(paths.size());
    for (size_t i = 0; i < paths.size(); ++i) index.try_emplace(fs::NormalizePath(paths[i]), i);
    return index;
}

using DeletedPathKeys = std::set<std::wstring, std::less<>>;

bool WithinDeletedPaths(const std::wstring& path, const DeletedPathKeys& deleted) {
    if (deleted.empty()) return false;
    const auto normalized = fs::NormalizePath(path);
    std::wstring_view prefix = normalized;
    for (;;) {
        if (deleted.contains(prefix)) return true;
        const auto separator = prefix.rfind(L'\\');
        if (separator == prefix.npos) return false;
        prefix = prefix.substr(0, separator);
    }
}

bool IsSinglePermanentTarget(const DeleteTarget& target) {
    return target.disposition == DeleteDisposition::Permanent && target.physical_paths.size() == 1;
}

bool IsRecursiveDeletePath(const std::wstring& source, size_t ancestor_size) {
    // Recursive deletion stops at a reparse point, including the selected ancestor itself.
    for (size_t end = ancestor_size; end != std::wstring::npos; end = source.find(L'\\', end + 1)) {
        const DWORD attrs = GetFileAttributesW(source.substr(0, end).c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY) ||
            (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
    }
    return true;
}

void OmitCoveredPermanentTargets(std::vector<DeleteTarget>& targets) {
    // Keep the pre-trim length for the same attribute probes on trailing-separator spellings.
    using SelectedPath = std::pair<std::wstring, size_t>;
    std::vector<SelectedPath> selected;
    selected.reserve(targets.size());
    for (const auto& target : targets) {
        if (!IsSinglePermanentTarget(target)) continue;
        auto path = fs::NormalizePath(target.physical_paths.front());
        const size_t length = path.size();
        while (!path.empty() && path.back() == L'\\') path.pop_back();
        selected.emplace_back(std::move(path), length);
    }
    if (selected.size() < 2) return;
    std::sort(selected.begin(), selected.end());
    selected.erase(std::unique(selected.begin(), selected.end()), selected.end());

    std::erase_if(targets, [&](const DeleteTarget& target) {
        if (!IsSinglePermanentTarget(target)) return false;
        const auto source = fs::NormalizePath(target.physical_paths.front());
        for (size_t split = source.size(); split != 0;) {
            split = source.rfind(L'\\', split - 1);
            if (split == std::wstring::npos) break;
            const auto prefix = std::wstring_view(source).substr(0, split);
            auto ancestor = std::lower_bound(selected.begin(), selected.end(), prefix,
                [](const SelectedPath& candidate, std::wstring_view key) { return candidate.first < key; });
            for (; ancestor != selected.end() && ancestor->first == prefix; ++ancestor) {
                if (source.size() > ancestor->second && IsRecursiveDeletePath(source, ancestor->second)) return true;
            }
        }
        return false;
    });
}

bool IsNetworkDeletionPath(std::wstring_view path) {
    const auto parsed = pulse::path::StripExtendedPathPrefix(path);
    if (parsed.starts_with(L"\\\\")) return true;
    if (fs::IsRemoteLikeDrive(parsed)) return true;
    if (parsed.size() < 3 || parsed[1] != L':') return false;
    const wchar_t drive[] = {parsed[0], L':', 0};
    wchar_t remote[32768]{};
    DWORD size = ARRAYSIZE(remote);
    return WNetGetConnectionW(drive, remote, &size) == NO_ERROR;
}

bool RecycleUnavailable(const std::wstring& path, std::unordered_map<std::wstring, bool>& volumes,
                        UINT drive_type = DRIVE_UNKNOWN) {
    wchar_t root[32768];
    if (!GetVolumePathNameW(path.c_str(), root, ARRAYSIZE(root))) return false;
    const auto volume = pulse::path::StripExtendedPathPrefix(root);
    auto [result, first] = volumes.try_emplace(volume, false);
    if (first && (drive_type == DRIVE_UNKNOWN || GetDriveTypeW(volume.c_str()) == drive_type)) {
        SHQUERYRBINFO info{sizeof(info)};
        const HRESULT hr = SHQueryRecycleBinW(volume.c_str(), &info);
        result->second = hr == E_FAIL || hr == E_NOTIMPL ||
            hr == HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED) || hr == HRESULT_FROM_WIN32(ERROR_INVALID_FUNCTION);
    }
    return result->second;
}

bool AddExistingRecyclePair(DeleteTarget& target, std::wstring& error) {
    if (target.physical_paths.empty()) return false;
    const auto index = fs::RecycleIndexPath(target.physical_paths.front());
    if (index.empty()) { error = l10n::Get(l10n::StringId::DeleteRecyclePathInvalid).c_str(); return false; }
    const DWORD attributes = GetFileAttributesW(index.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES) target.physical_paths.push_back(index);
    else {
        const DWORD code = GetLastError();
        if (code != ERROR_FILE_NOT_FOUND && code != ERROR_PATH_NOT_FOUND) {
            error = l10n::Get(l10n::StringId::DeleteRecycleMetadataUnreadable).c_str();
            return false;
        }
    }
    return true;
}
}

DeletePlan BuildDeletePlan(const OpRequest& request, uint64_t task_id, std::wstring& error) {
    DeletePlan plan;
    plan.task_id = task_id;
    plan.origin = request.is_undo ? DeleteOrigin::Undo : request.delete_origin;
    if (!IsDeleteOperation(request.type)) { error = l10n::Get(l10n::StringId::DeleteRequestInvalid).c_str(); return plan; }
    for (const auto& source : request.sources) {
        if (pulse::path::IsDriveRootPath(source)) {
            error = l10n::Get(l10n::StringId::DeleteDriveRootBlocked).c_str();
            return {};
        }
    }
    for (const auto& target : request.delete_targets) {
        if (pulse::path::IsDriveRootPath(target.path) ||
            std::any_of(target.physical_paths.begin(), target.physical_paths.end(), pulse::path::IsDriveRootPath)) {
            error = l10n::Get(l10n::StringId::DeleteDriveRootBlocked).c_str();
            return {};
        }
    }
    std::vector<DeleteRequestTarget> requested = request.delete_targets;
    if (request.type == OpType::EmptyRecycle) {
        plan.origin = DeleteOrigin::EmptyRecycle;
        std::vector<fs::DirEntry> entries;
        const DWORD drives = GetLogicalDrives();
        bool complete = drives != 0;
        for (int i = 0; i < 26; ++i) {
            if ((drives & (1u << i)) == 0) continue;
            const wchar_t root[] = {static_cast<wchar_t>(L'A' + i), L':', L'\\', 0};
            const UINT type = GetDriveTypeW(root);
            if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE) continue;
            if (fs::IsRemoteLikeDrive(root)) continue;
            if (!fs::EnumerateRecycleBinAtRoot(std::wstring(root) + L"$Recycle.Bin", entries)) complete = false;
        }
        if (!complete) { error = l10n::Get(l10n::StringId::DeleteRecycleEnumerationIncomplete).c_str(); return plan; }
        requested.clear();
        for (const auto& entry : entries) requested.push_back({entry.full_path, {entry.recycle_path}, true});
    } else if (requested.empty()) {
        for (const auto& path : request.sources) requested.push_back({path, {path}, false});
    }
    std::unordered_map<std::wstring, bool> recycle_volumes;
    for (const auto& item : requested) {
        DeleteTarget target;
        target.path = item.path;
        target.physical_paths = item.physical_paths;
        if (request.type == OpType::RecycleDelete) {
            const bool network = std::any_of(target.physical_paths.begin(), target.physical_paths.end(), IsNetworkDeletionPath);
            const bool removable = !network && !request.is_undo &&
                std::any_of(target.physical_paths.begin(), target.physical_paths.end(), [&](const auto& path) {
                    return RecycleUnavailable(path, recycle_volumes, DRIVE_REMOVABLE);
                });
            target.disposition = network || removable ? DeleteDisposition::Permanent : DeleteDisposition::RecycleRequested;
            if (network) target.reason = l10n::Get(l10n::StringId::DeleteReasonNetwork);
            if (removable) target.reason = l10n::Get(l10n::StringId::DeleteReasonRemovable);
        } else {
            target.disposition = DeleteDisposition::Permanent;
            if (item.recycle_item && !AddExistingRecyclePair(target, error)) return {};
            target.reason = l10n::Get(item.recycle_item ? l10n::StringId::DeleteReasonRecycle
                : l10n::StringId::DeleteReasonExplicit);
        }
        plan.targets.push_back(std::move(target));
    }
    OmitCoveredPermanentTargets(plan.targets);
    for (const auto& target : plan.targets)
        for (const auto& path : target.physical_paths)
            if (!ipc::IsLosslessDeleteShellPath(path)) {
                error = l10n::Get(l10n::StringId::DeleteShellPathLossy).c_str();
                return {};
            }
    return plan;
}

bool IsDeleteSnapshotComplete(const DeletePlan& plan, const std::vector<std::wstring>& confirmed_paths) {
    if (plan.targets.empty() || confirmed_paths.empty()) return false;
    const auto confirmed = IndexNormalizedPaths(confirmed_paths);
    for (const auto& target : plan.targets) {
        if (target.physical_paths.empty()) return false;
        for (const auto& root : target.physical_paths)
            if (!confirmed.contains(fs::NormalizePath(root))) return false;
    }
    return true;
}

std::vector<std::wstring> MapDeletedTargets(const DeletePlan& plan,
                                          const std::vector<std::wstring>& confirmed_paths) {
    if (confirmed_paths.empty()) return {};
    const auto confirmed = IndexNormalizedPaths(confirmed_paths);
    std::vector<std::wstring> logical;
    for (const auto& target : plan.targets)
        if (!target.physical_paths.empty() && confirmed.contains(fs::NormalizePath(target.physical_paths.front())))
            logical.push_back(target.path);
    return logical;
}

std::optional<DeleteConfirmation> OpsManager::PendingDeleteConfirmation() const {
    return delete_service_.Pending();
}

void OpsManager::ResolveDeleteConfirmation(uint64_t token, bool accepted) {
    std::lock_guard<std::mutex> lock(delete_wait_mutex_);
    if (delete_service_.Resolve(token, accepted)) delete_wait_cv_.notify_all();
}

std::vector<DeleteOutcome> OpsManager::DrainDeleteOutcomes() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<DeleteOutcome> results(delete_outcomes_.begin(), delete_outcomes_.end());
    delete_outcomes_.clear();
    return results;
}

// Transfer callback flags do not encode IFileOperation's recycle mode.
// Only actual recycle failures can request a new permanent-delete confirmation.
bool NeedsPermanentDeleteConfirmation(HRESULT error) noexcept {
    return error == COPYENGINE_E_RECYCLE_FORCE_NUKE || error == COPYENGINE_E_RECYCLE_SIZE_TOO_BIG ||
        error == COPYENGINE_E_RECYCLE_PATH_TOO_LONG || error == COPYENGINE_E_RECYCLE_BIN_NOT_FOUND;
}

bool IsDeleteBackendLost(HRESULT error) noexcept {
    return error == HRESULT_FROM_WIN32(ERROR_BROKEN_PIPE) ||
        error == HRESULT_FROM_WIN32(ERROR_PIPE_NOT_CONNECTED) ||
        error == HRESULT_FROM_WIN32(ERROR_TIMEOUT) || error == ipc::kMalformedDeleteResult;
}

void OpsManager::FinishDelete(const QueueItem& item, std::wstring error,
                              const std::vector<std::wstring>& deleted_paths, bool executed, bool uncertain,
                               const std::vector<std::wstring>& recycled_paths,
                               const std::vector<std::wstring>& recycle_destinations, bool cancelled,
                               const LockReport& locks, HRESULT failure_hr, const std::wstring& failed_path) {
    DeletedPathKeys removed_paths;
    for (const auto* paths : {&deleted_paths, &recycled_paths}) {
        for (const auto& path : *paths) {
            auto normalized = fs::NormalizePath(path);
            while (!normalized.empty() && normalized.back() == L'\\') normalized.pop_back();
            removed_paths.insert(std::move(normalized));
        }
    }
    bool was_admitted = false;
    CompletedOperation completed;
    completed.type = OpType::RealDelete;
    completed.task_id = item.seq;
    completed.sources = deleted_paths;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!deleted_paths.empty()) completions_.push_back(std::move(completed));
        if (!recycled_paths.empty()) {
            CompletedOperation recycled;
            recycled.type = OpType::RecycleDelete; recycled.task_id = item.seq; recycled.sources = recycled_paths;
            completions_.push_back(std::move(recycled));
            if (record_undo_ && !item.req.is_undo) {
                UndoEntry undo;
                undo.type = OpType::RecycleDelete; undo.sources = recycled_paths;
                undo.destinations = recycle_destinations;
                undo.supported = undo.destinations.size() == undo.sources.size() &&
                    std::none_of(undo.destinations.begin(), undo.destinations.end(), [](const auto& path) { return path.empty(); });
                undo_.push_back(std::move(undo));
                ++undo_revision_;
            }
        }
        if (item.req.undo_revision && item.req.undo_revision == undo_revision_ && !undo_.empty() &&
            (!deleted_paths.empty() || !recycled_paths.empty() || uncertain)) {
            // Partial deletion cannot safely replay the full inverse either.
            if (uncertain) undo_.back().supported = false;
            else undo_.pop_back();
            ++undo_revision_;
        }
        std::vector<FileIdentity> deleted_identities;
        if (active_item_ && active_item_->seq == item.seq) {
            const auto& active = *active_item_;
            for (size_t i = 0; i < active.req.sources.size() && i < active.retry_source_references.size(); ++i) {
                const auto& source = active.req.sources[i];
                FileIdentity identity;
                if (WithinDeletedPaths(source, removed_paths) &&
                    ReadFileIdentity(active.retry_source_references[i].Get(), identity) && identity.Valid())
                    deleted_identities.push_back(identity);
            }
        }
        for (auto& entry : undo_) {
            if (entry.produced_references.empty()) continue;
            // Earlier history may still name the object before a later rename.
            // Compare live handles: network providers can change their provisional IDs.
            const bool retained_deleted_object = std::any_of(entry.produced_references.begin(),
                entry.produced_references.end(), [&](const auto& reference) {
                    FileIdentity current;
                    return reference.Get() && ReadFileIdentity(reference.Get(), current) && current.Valid() &&
                        std::find(deleted_identities.begin(), deleted_identities.end(), current) != deleted_identities.end();
                });
            const auto& paths = entry.destinations.empty() ? entry.sources : entry.destinations;
            if (retained_deleted_object || std::any_of(paths.begin(), paths.end(), [&](const auto& path) {
                return WithinDeletedPaths(path, removed_paths);
            })) {
                entry.supported = false;
                entry.produced_references.clear();
                ++undo_revision_;
            }
        }
        delete_outcomes_.push_back({item.seq, !deleted_paths.empty() || !recycled_paths.empty(), uncertain});
        if (item.recovery_sequence != 0) {
            scheduled_recovery_.erase(item.recovery_sequence);
            if (executed) std::erase_if(pending_recovery_, [&](const RecoveryEntry& entry) {
                return entry.sequence == item.recovery_sequence;
            });
        }
        if (active_item_ && active_item_->seq == item.seq) {
            was_admitted = true;
            // A failed or cancelled batch can have partial side effects, so undo
            // stays conservative. Only missing or inconsistent results need recovery.
            const bool terminal_failure = (cancelled || FAILED(failure_hr)) && !IsDeleteBackendLost(failure_hr);
            if (uncertain && !terminal_failure) {
                RecoveryEntry recovery;
                recovery.sequence = item.seq; recovery.request = active_item_->req;
                recovery.was_active = true;
                pending_recovery_.push_back(std::move(recovery));
            }
            active_item_.reset();
        }
    }
    if (was_admitted) PersistJournal();
    InvalidateRecycleUndo(deleted_paths);
    RefreshRecycleUndoValidity();
    delete_active_.store(false);
    delete_service_.Cancel();
    SetStatus([&](OpStatus& status) {
        status.active = false; status.percent = -1;
        status.task_id = item.seq; status.type = item.req.type;
        status.locked_path = locks.path; status.lock_owners = locks.owners;
        status.lock_retry_available = lock_retry_.has_value();
        status.pending_delete_paths = locks.pending_delete_paths;
        ++status.completed_ops;
        if (!executed) ++status.deletes_without_mutation;
        status.completed_items = deleted_paths.size() + recycled_paths.size();
        status.phase = cancelled ? OpPhase::Cancelled :
            !uncertain && SUCCEEDED(failure_hr) && error.empty() && status.completed_items != 0 ? OpPhase::Completed : OpPhase::Failed;
        status.last_error = cancelled ? L"" : std::move(error);
        status.failure_hr = cancelled || status.phase == OpPhase::Completed ? S_OK :
            FAILED(failure_hr) ? failure_hr : E_FAIL;
        status.failed_path = cancelled || status.phase == OpPhase::Completed ? L"" : failed_path;
        status.summary = cancelled ? l10n::Get(executed ? l10n::StringId::Cancel : l10n::StringId::DeleteCancelled) :
            status.phase == OpPhase::Completed ? l10n::Get(l10n::StringId::DeleteFinished) : status.last_error;
    });
}

OpsManager::QueueItem OpsManager::RemainingDeleteRetry(const QueueItem& admitted, const DeletePlan& accepted,
    const std::vector<std::wstring>& actual) {
    const auto admitted_paths = IndexSourcePaths(admitted.req.sources);
    const auto completed = IndexNormalizedPaths(actual);
    QueueItem retry = admitted;
    retry.req.sources.clear(); retry.req.delete_targets.clear();
    retry.retry_source_references.clear();
    retry.req.undo_produced_identities.clear();
    retry.req.undo_versions.clear();
    retry.close_first.clear();
    for (const auto& target : accepted.targets) {
        DeleteRequestTarget remaining{target.path, {}, false};
        for (const auto& root : target.physical_paths) {
            if (completed.contains(fs::NormalizePath(root))) continue;
            const DWORD attributes = GetFileAttributesW(root.c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES) {
                const DWORD code = GetLastError();
                if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) continue;
                // Access failure is not evidence that a selected root vanished.
            }
            remaining.physical_paths.push_back(root);
            retry.req.sources.push_back(root);
            const auto source = admitted_paths.find(root);
            if (source != admitted_paths.end()) {
                const size_t index = source->second;
                if (index < admitted.retry_source_references.size())
                    retry.retry_source_references.push_back(admitted.retry_source_references[index]);
                if (index < admitted.req.undo_produced_identities.size())
                    retry.req.undo_produced_identities.push_back(admitted.req.undo_produced_identities[index]);
                if (index < admitted.req.undo_versions.size())
                    retry.req.undo_versions.push_back(admitted.req.undo_versions[index]);
            }
        }
        if (!remaining.physical_paths.empty()) retry.req.delete_targets.push_back(std::move(remaining));
    }
    return retry;
}

void OpsManager::RunDelete(const QueueItem& item,
    const std::vector<std::wstring>& prior_deleted, const std::vector<std::wstring>& prior_recycled,
    const std::vector<std::wstring>& prior_recycle_destinations) {
    auto finish = [&](std::wstring error, const std::vector<std::wstring>& deleted = std::vector<std::wstring>{},
        bool executed = false, bool uncertain = false,
        const std::vector<std::wstring>& recycled = std::vector<std::wstring>{},
        const std::vector<std::wstring>& destinations = std::vector<std::wstring>{},
        bool cancelled = false, const LockReport& locks = LockReport{}, HRESULT failure_hr = S_OK,
        const std::wstring& failed_path = std::wstring{}) {
        auto all_deleted = prior_deleted; all_deleted.insert(all_deleted.end(), deleted.begin(), deleted.end());
        auto all_recycled = prior_recycled; all_recycled.insert(all_recycled.end(), recycled.begin(), recycled.end());
        auto all_destinations = prior_recycle_destinations;
        all_destinations.insert(all_destinations.end(), destinations.begin(), destinations.end());
        FinishDelete(item, std::move(error), all_deleted,
            executed || !prior_deleted.empty() || !prior_recycled.empty(), uncertain,
            all_recycled, all_destinations, cancelled, locks, failure_hr, failed_path);
    };
    {
        std::lock_guard<std::mutex> lock(mutex_);
        delete_active_.store(true);
        delete_item_progress_.Reset({});
        delete_cancel_.store(stopping_.load() || lock_retry_cancel_.load());
    }
    shell_cancel_requested_.store(false);
    if (stopping_.load()) { finish(L"", {}, false, false, {}, {}, true); return; }
    SetStatus([&](OpStatus& status) {
        status.active = true; status.type = item.req.type; status.task_id = item.seq;
        status.phase = OpPhase::Scanning; status.percent = -1;
        status.summary = l10n::Get(l10n::StringId::DeletePreparing);
        status.last_error.clear(); status.current_item.clear();
        status.failure_hr = S_OK; status.failed_path.clear();
        status.source_label = !item.req.delete_targets.empty() ? item.req.delete_targets.front().path :
            !item.req.sources.empty() ? item.req.sources.front() : L"";
        status.destination_label.clear();
        status.total_items = status.completed_items = status.total_bytes = status.transferred_bytes = 0;
        status.bytes_per_second = status.peak_bytes_per_second = 0; status.eta_seconds = 0;
    });
    if (item.req.undo_revision) {
        bool stale = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stale = item.req.undo_revision != undo_revision_ || undo_.empty();
        }
        if (stale) { finish(L"", {}, false, false, {}, {}, true); return; }
    }
    std::wstring error;
    std::wstring identity_failed_path;
    const bool produced_undo = item.req.is_undo && item.req.delete_origin == DeleteOrigin::Undo;
    bool review_contents = false;
    if (produced_undo && !ValidateProducedUndo(item.req.sources, item.req.undo_produced_identities,
        item.req.undo_versions, review_contents, error, identity_failed_path)) {
        {
            std::lock_guard lock(mutex_);
            if (item.req.undo_revision == undo_revision_ && !undo_.empty()) {
                undo_.back().supported = false;
                ++undo_revision_;
            }
        }
        finish(std::move(error), {}, false, false, {}, {}, false, {}, E_ACCESSDENIED, identity_failed_path);
        return;
    }
    const auto& batch = item.req.duplicate_batch;
    if ((item.req.delete_origin == DeleteOrigin::Duplicates) != static_cast<bool>(batch) ||
        (batch && (item.req.type != OpType::RecycleDelete || item.req.is_undo || batch->revoked))) {
        finish(l10n::Pick(L"查重清单已失效，请重新检查。", L"Review the changed duplicate selection."));
        return;
    }
    auto plan = BuildDeletePlan(item.req, item.seq, error);
    if (!error.empty()) { finish(std::move(error)); return; }
    DuplicateRecycleGuard duplicate_guard;
    if (batch) {
        ULONGLONG next = 0;
        const auto progress = [&](size_t index, const std::wstring& path) {
            const auto now = GetTickCount64();
            if (now < next) return;
            next = now + 100;
            SetStatus([&](OpStatus& status) {
                status.summary = l10n::Pick(L"正在核验重复文件", L"Verifying duplicates");
                status.current_item = path;
                status.percent = WorkProgressPercent(index, plan.targets.size());
            });
        };
        if (!duplicate_guard.Verify(*batch, plan, delete_cancel_, progress, error)) {
            finish(std::move(error), {}, false, false, {}, {}, delete_cancel_ || stopping_);
            return;
        }
    }
    bool copy_undo = false;
    if (produced_undo &&
        item.req.type == OpType::RecycleDelete && item.req.delete_targets.empty()) {
        std::lock_guard lock(mutex_);
        copy_undo = item.req.undo_revision == undo_revision_ && !undo_.empty() &&
            undo_.back().supported && undo_.back().type == OpType::Copy &&
            undo_.back().destinations == item.req.sources &&
            undo_.back().produced_identities == item.req.undo_produced_identities;
    }
    if (copy_undo) {
        std::unordered_map<std::wstring, bool> volumes;
        for (auto& target : plan.targets) {
            if (delete_cancel_.load() || stopping_.load()) { finish({}, {}, false, false, {}, {}, true); return; }
            if (target.disposition == DeleteDisposition::RecycleRequested && target.physical_paths.size() == 1 &&
                RecycleUnavailable(target.physical_paths.front(), volumes))
                target.disposition = DeleteDisposition::Permanent;
        }
    }
    if (produced_undo && !copy_undo &&
        std::any_of(plan.targets.begin(), plan.targets.end(), [](const auto& target) {
            return target.disposition == DeleteDisposition::Permanent;
        })) {
        finish(l10n::Get(l10n::StringId::DeleteNativeUndoUnavailable).c_str(), {}, false,
            false, {}, {}, false, {}, E_ACCESSDENIED);
        return;
    }
    // Freeze the objects before publishing confirmation. Path strings alone
    // would authorize a replacement created while the dialog is open.
    QueueItem admitted = item;
    admitted.req.sources.clear();
    // Retries use the exact handles retained below, including any extra recycle metadata.
    admitted.req.delete_identities.clear();
    admitted.queued_delete = false;
    admitted.retry_source_references.clear();
    const bool has_retry_references = !item.retry_source_references.empty();
    const auto& selected = item.req.delete_identities;
    if (!selected.empty() && selected.size() != item.req.sources.size()) {
        finish(l10n::Get(l10n::StringId::OperationFailedMessage), {}, false, false, {}, {}, false, {}, E_INVALIDARG);
        return;
    }
    std::optional<SourcePathIndex> original_paths;
    if (produced_undo || has_retry_references || !selected.empty())
        original_paths.emplace(IndexSourcePaths(item.req.sources));
    plan.review_queued_selection = item.queued_delete && selected.empty();
    plan.review_folder_contents = review_contents;
    size_t checked_targets = 0;
    ULONGLONG next_scan_update = 0;
    for (const auto& target : plan.targets) {
        const auto now = GetTickCount64();
        if (!batch && now >= next_scan_update) {
            next_scan_update = now + 100;
            SetStatus([&](OpStatus& status) {
                if (status.phase != OpPhase::Scanning) return;
                status.current_item = std::to_wstring(checked_targets + 1) + L" / " +
                    std::to_wstring(plan.targets.size()) + L"  " + target.path;
                status.percent = checked_targets ? WorkProgressPercent(checked_targets, plan.targets.size()) : -1.0f;
            });
        }
        ++checked_targets;
        for (const auto& root : target.physical_paths) {
            auto reference = FileObjectReference::Open(root);
            if (batch && (!reference.Get() || reference.identity != duplicate_guard.targets[checked_targets - 1])) {
                finish(l10n::Pick(L"文件已变化，请重新扫描。", L"A file changed. Scan again."),
                    {}, false, false, {}, {}, false, {}, HRESULT_FROM_WIN32(ERROR_FILE_INVALID), root);
                return;
            }
            if (original_paths) {
                const auto source = original_paths->find(root);
                const size_t index = source != original_paths->end() ? source->second : item.req.sources.size();
                if (index < selected.size() && selected[index].Valid()) {
                    if (!reference.Get() || reference.identity != selected[index]) {
                        finish(l10n::Pick(L"所选项目已更改或无法核实，已停止删除。请刷新后重新选择。",
                            L"Deletion stopped. The selection changed or could not be verified. Refresh and select again."),
                            {}, false, false, {}, {}, false, {}, HRESULT_FROM_WIN32(ERROR_FILE_INVALID), root);
                        return;
                    }
                } else if (item.queued_delete) {
                    plan.review_queued_selection = true;
                }
                if (produced_undo && (index >= item.req.undo_produced_identities.size() ||
                    reference.identity != item.req.undo_produced_identities[index])) reference = {};
                if (has_retry_references) {
                    if (index >= item.retry_source_references.size() ||
                        !item.retry_source_references[index].Matches(reference.Get())) reference = {};
                    else reference = item.retry_source_references[index];
                }
            }
            if (!reference.Get() && (item.req.is_undo || has_retry_references)) {
                finish(l10n::Get(l10n::StringId::OperationFailedMessage), {}, false, false,
                    {}, {}, false, {}, HRESULT_FROM_WIN32(ERROR_FILE_INVALID), root);
                return;
            }
            admitted.req.sources.push_back(root);
            admitted.retry_source_references.push_back(std::move(reference));
        }
    }
    if (batch && batch->revoked) { finish({}, {}, false, false, {}, {}, true); return; }
    const auto prepared = delete_service_.Prepare(std::move(plan));
    if (prepared.decision == DeleteDecision::Blocked) {
        finish(l10n::Get(l10n::StringId::DeleteUnknownStopped)); return;
    }
    if (delete_cancel_.load() || stopping_.load()) delete_service_.Cancel();
    bool no_presenter = false, confirmation_expired = false;
    if (prepared.decision == DeleteDecision::AwaitingConfirmation) {
        // No presenter, shutdown, rejection and timeout all fail closed.
        if (!notify_ || !IsWindow(ui_hwnd_.load())) {
            no_presenter = true;
            delete_service_.Cancel();
        } else {
            SetStatus([&](OpStatus& status) {
                status.phase = OpPhase::WaitingForDeleteConfirmation;
                status.percent = -1.0f;
                status.current_item.clear();
                status.summary = l10n::Get(l10n::StringId::DeleteWaiting);
            });
            std::unique_lock<std::mutex> lock(delete_wait_mutex_);
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(2);
            while (delete_service_.Pending() && !delete_cancel_.load() && !stopping_.load()) {
                if (delete_wait_cv_.wait_until(lock, deadline) == std::cv_status::timeout) {
                    confirmation_expired = true;
                    delete_service_.Cancel(); break;
                }
            }
        }
    }
    auto accepted = delete_service_.TakeAccepted(prepared.token);
    if (!accepted || delete_cancel_.load() || stopping_.load()) {
        const bool cancelled = delete_cancel_.load() || stopping_.load() ||
            (!no_presenter && !confirmation_expired && delete_service_.WasRejected(prepared.token));
        finish(l10n::Get(cancelled ? l10n::StringId::DeleteCancelled : l10n::StringId::OperationFailedMessage),
            {}, false, false, {}, {}, cancelled);
        return;
    }
    std::vector<std::wstring> permanent_roots, recycle_roots;
    if (produced_undo) {
        bool now_nonempty = false;
        if (!ValidateProducedUndo(item.req.sources, item.req.undo_produced_identities,
                item.req.undo_versions, now_nonempty, error, identity_failed_path) ||
            (now_nonempty && !accepted->review_folder_contents)) {
            if (error.empty()) error = l10n::Get(l10n::StringId::OperationUndoRecordChanged);
            finish(std::move(error), {}, false, false, {}, {}, false, {}, E_ACCESSDENIED, identity_failed_path);
            return;
        }
    }
    if (batch && !duplicate_guard.Current(*batch)) {
        finish(l10n::Pick(L"保留文件或回收清单已变化，请重新检查。",
            L"The keeper or the selection changed. Review the duplicates again."));
        return;
    }
    for (const auto& target : accepted->targets) {
        if (target.disposition != DeleteDisposition::Permanent &&
            target.disposition != DeleteDisposition::RecycleRequested) {
            finish(l10n::Get(l10n::StringId::DeleteUnknownStopped)); return;
        }
        auto& group = target.disposition == DeleteDisposition::Permanent ? permanent_roots : recycle_roots;
        group.insert(group.end(), target.physical_paths.begin(), target.physical_paths.end());
    }
    const bool recycle = !recycle_roots.empty();
    admitted.req.type = recycle ? OpType::RecycleDelete : OpType::RealDelete; // Freeze empty-bin roots.
    admitted.req.delete_targets.clear();
    for (const auto& target : accepted->targets)
        admitted.req.delete_targets.push_back({target.path, target.physical_paths, false});
    {
        std::lock_guard<std::mutex> lock(mutex_);
        active_item_ = admitted;
        // Preserve a Recovery reservation until the backend is actually attempted.
    }
    PersistJournal();
    if (delete_cancel_.load() || stopping_.load()) {
        finish(L"", {}, false, false, {}, {}, true); return;
    }
    SetStatus([&](OpStatus& status) {
        delete_item_progress_.Reset(*accepted, prior_deleted.size() + prior_recycled.size());
        status.phase = OpPhase::Running;
        status.percent = -1.0f;
        status.current_item.clear();
        status.total_items = delete_item_progress_.Total();
        status.completed_items = delete_item_progress_.Completed();
        status.summary = l10n::Get(recycle ? l10n::StringId::Delete : l10n::StringId::PermanentDelete);
    });
    std::vector<std::wstring> actual, recycled, recycle_destinations;
    std::wstring failed_path;
    uint32_t hr = 0;
    HRESULT deferred_error = S_OK;
    std::wstring deferred_path, deferred_message;
    bool cancelled = false;
    uint64_t execution_token = prepared.token;
    const auto admitted_paths = IndexSourcePaths(admitted.req.sources);
    // One confirmed snapshot, separate backend modes. Never permanently delete
    // the local members of a mixed network/local batch just to suppress Shell UI.
    for (const auto& group : {std::pair{false, permanent_roots}, std::pair{true, recycle_roots}}) {
        if (group.second.empty()) continue;
        if (!execution_token) { hr = static_cast<uint32_t>(E_UNEXPECTED); break; }
        std::vector<FileIdentity> expected_identities;
        expected_identities.reserve(group.second.size());
        for (const auto& path : group.second) {
            const auto source = admitted_paths.find(path);
            const size_t index = source != admitted_paths.end() ? source->second : admitted.req.sources.size();
            auto current = FileObjectReference::Open(path);
            if (index >= admitted.retry_source_references.size() ||
                (admitted.retry_source_references[index].Get() &&
                 !admitted.retry_source_references[index].Matches(current.Get()))) {
                hr = static_cast<uint32_t>(HRESULT_FROM_WIN32(ERROR_FILE_INVALID));
                error = l10n::Get(l10n::StringId::OperationFailedMessage); failed_path = path; break;
            }
            expected_identities.push_back(admitted.retry_source_references[index].identity);
        }
        // Identity proof is mandatory for undo/retry. Ordinary Shell operations
        // also work on providers that cannot expose persistent file IDs.
        if (batch && (batch->revoked || expected_identities != duplicate_guard.targets)) {
            hr = static_cast<uint32_t>(HRESULT_FROM_WIN32(ERROR_FILE_INVALID));
            error = l10n::Pick(L"文件或回收清单已变化，请重新检查。", L"Files or selection changed. Review again.");
            break;
        }
        if (std::any_of(expected_identities.begin(), expected_identities.end(), [](const auto& value) { return !value.Valid(); }))
            expected_identities.clear();
        if (FAILED(static_cast<HRESULT>(hr))) break;
        ShellCompletion completion;
        if (group.first && shell_elevation_authorized_) {
            ipc::ShellOperationRequest request;
            request.kind = ipc::ShellOperationKind::Recycle;
            for (size_t i = 0; i < group.second.size(); ++i)
                request.items.push_back({group.second[i], {},
                    expected_identities.empty() ? FileIdentity{} : expected_identities[i], {}});
            const auto result = RecycleWithElevation(request, ui_hwnd_.load(),
                [&] { return stopping_.load() || delete_cancel_.load() || shell_cancel_requested_.load(); },
                [&](size_t done, size_t total, const std::wstring& path) {
                    shell_activity_tick_ = GetTickCount64();
                    SetStatus([&](OpStatus& status) {
                        status.current_item = path;
                        status.percent = total ? static_cast<float>(100.0 * done / total) : -1.0f;
                    });
                });
            completion.hr = static_cast<uint32_t>(result.hr);
            completion.cancelled = result.cancelled; completion.failed_path = result.failed_path;
            completion.error = format::FileOperationErrorText(result.hr);
            for (const auto& output : result.items) if (SUCCEEDED(output.hr) && !output.skipped && !output.destination.empty()) {
                completion.recycled_paths.push_back(output.source);
                completion.recycle_destinations.push_back(output.destination);
            }
        } else {
            shell_activity_tick_ = GetTickCount64();
            auto& client = ipc::ShellClient::Instance();
            uint32_t id = 0;
            {
                // Linearize Cancel/Stop against the destructive send handoff. No mutex
                // is held during confirmation, and no backend retry is allowed.
                std::unique_lock<std::mutex> lock(delete_wait_mutex_);
                if (delete_cancel_.load() || stopping_.load()) {
                    lock.unlock();
                    cancelled = true; break;
                }
                id = client.DeleteAuthorized(group.second, execution_token, group.first, ui_hwnd_.load(), expected_identities,
                    ShellOwner(), shell_elevation_authorized_);
                current_req_id_.store(id);
            }
            if (delete_cancel_.load() || shell_cancel_requested_.load()) client.Cancel(id);
            if (id == 0) { hr = static_cast<uint32_t>(E_FAIL); break; }
            if (!WaitShellDone(id, completion)) {
                // WaitShellDone already bumps the finished-task counter. Preserve an
                // uncertain active plan: the backend may have mutated before Stop.
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    delete_outcomes_.push_back({item.seq, false, true});
                    if (item.req.undo_revision && item.req.undo_revision == undo_revision_ && !undo_.empty()) {
                        undo_.back().supported = false; ++undo_revision_;
                    }
                    if (active_item_ && active_item_->seq == item.seq) {
                        if (item.recovery_sequence != 0) {
                            std::erase_if(pending_recovery_, [&](const RecoveryEntry& entry) { return entry.sequence == item.recovery_sequence; });
                            scheduled_recovery_.erase(item.recovery_sequence);
                        }
                        pending_recovery_.push_back({item.seq, active_item_->req, true});
                        active_item_.reset();
                    }
                }
                PersistJournal();
                delete_active_.store(false);
                return;
            }
        }
        hr = completion.hr;
        cancelled = completion.cancelled;
        error = std::move(completion.error);
        {
            const auto requested = IndexNormalizedPaths(group.second);
            for (const auto& path : completion.deleted_paths)
                if (requested.contains(fs::NormalizePath(path))) actual.push_back(path);
            for (size_t i = 0; i < completion.recycled_paths.size(); ++i) {
                const auto& path = completion.recycled_paths[i];
                if (requested.contains(fs::NormalizePath(path))) {
                    recycled.push_back(path);
                    recycle_destinations.push_back(i < completion.recycle_destinations.size() ? completion.recycle_destinations[i] : L"");
                }
            }
            failed_path = std::move(completion.failed_path);
        }
        if (cancelled) break;
        if (FAILED(static_cast<HRESULT>(hr))) {
            const auto failure = static_cast<HRESULT>(hr);
            if (!format::IsDeleteItemFailure(failure)) break;
            if (SUCCEEDED(deferred_error) || (IsLockFailure(failure) && !IsLockFailure(deferred_error))) {
                deferred_error = failure;
                deferred_path = failed_path;
                deferred_message = error;
            }
            hr = 0;
        }
        if (!group.first && !recycle_roots.empty())
            execution_token = delete_service_.ReserveExecutionToken(prepared.token);
    }
    if (SUCCEEDED(static_cast<HRESULT>(hr)) && FAILED(deferred_error)) {
        hr = static_cast<uint32_t>(deferred_error);
        failed_path = std::move(deferred_path);
        error = std::move(deferred_message);
    }
    const auto logical = MapDeletedTargets(*accepted, actual);
    std::vector<std::wstring> logical_recycled, logical_destinations;
    if (!recycled.empty()) {
        const auto recycled_index = IndexNormalizedPaths(recycled);
        for (const auto& target : accepted->targets) {
            if (target.physical_paths.empty()) continue;
            const auto found = recycled_index.find(fs::NormalizePath(target.physical_paths.front()));
            if (found == recycled_index.end()) continue;
            logical_recycled.push_back(target.path);
            logical_destinations.push_back(recycle_destinations[found->second]);
        }
    }
    actual.insert(actual.end(), recycled.begin(), recycled.end());
    const bool physical_complete = IsDeleteSnapshotComplete(*accepted, actual);
    if (cancelled) error = l10n::Get(l10n::StringId::Cancel);
    else if (FAILED(static_cast<HRESULT>(hr)) && error.empty()) error = l10n::Get(l10n::StringId::OperationFailedMessage);
    else if (!physical_complete && error.empty()) error = l10n::Get(l10n::StringId::DeleteRootsUnconfirmed).c_str();
    const bool backend_lost = IsDeleteBackendLost(static_cast<HRESULT>(hr));
    const bool uncertain = backend_lost || !physical_complete;
    if (!batch && !item.req.is_undo && !cancelled && !delete_cancel_.load() && !stopping_.load() &&
        NeedsPermanentDeleteConfirmation(static_cast<HRESULT>(hr))) {
        // The recycle-only host refused fallback before mutation. Admit only
        // the remaining exact roots again, now visibly as permanent in Pulse.
        auto fallback = RemainingDeleteRetry(admitted, *accepted, actual);
        fallback.req.type = OpType::RealDelete;
        if (!fallback.req.sources.empty()) {
            auto deleted = prior_deleted; deleted.insert(deleted.end(), logical.begin(), logical.end());
            auto recycled_done = prior_recycled;
            recycled_done.insert(recycled_done.end(), logical_recycled.begin(), logical_recycled.end());
            auto destinations = prior_recycle_destinations;
            destinations.insert(destinations.end(), logical_destinations.begin(), logical_destinations.end());
            // Keep the same active task through the new Pulse decision. No
            // intermediate completion or undo consumption is published.
            RunDelete(fallback, deleted, recycled_done, destinations);
            return;
        }
    }
    LockReport locks;
    // Partial duplicate batches must be rebuilt from the remaining visible rows.
    if ((!batch || (actual.empty() && admitted.req.sources == item.req.sources)) && !cancelled && !backend_lost &&
        (MayBeLockFailure(static_cast<HRESULT>(hr)) || format::FileOperationMessageCode(static_cast<HRESULT>(hr)) == ERROR_PRIVILEGE_NOT_HELD ||
            format::FileOperationMessageCode(static_cast<HRESULT>(hr)) == ERROR_ELEVATION_REQUIRED)) {
        QueueItem retry = RemainingDeleteRetry(admitted, *accepted, actual);
        if (!retry.req.sources.empty()) {
            if (!item.req.undo_revision) locks = CaptureLockedFailure(retry, static_cast<HRESULT>(hr), failed_path,
            [&] { return stopping_.load() || delete_cancel_.load(); });
            if (locks.owners.empty() && !IsLockFailure(static_cast<HRESULT>(hr)))
                CaptureElevationFailure(std::move(retry), static_cast<HRESULT>(hr), failed_path);
        }
    }
    InvalidateRecycleUndo(actual, backend_lost);
    admitted.retry_source_references.clear();
    finish(std::move(error), logical, true, uncertain, logical_recycled, logical_destinations, cancelled, locks,
        static_cast<HRESULT>(hr), failed_path);
}
}

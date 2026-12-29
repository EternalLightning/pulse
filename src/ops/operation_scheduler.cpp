// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.

#include "../common/path_parent.h"
#include "ops_manager.h"
#include <objbase.h>
#include "../common/file_name.h"
#include "../common/path_utils.h"
#include <algorithm>
#include <filesystem>

namespace pulse::ops {

ipc::ShellClient& OpsManager::OperationClient() const {
    return scheduler_owner_ ? ipc::ShellClient::TransferInstance() : ipc::ShellClient::Instance();
}

std::shared_ptr<OpsManager> OpsManager::ParallelCopy(uint64_t task_id) const {
    std::lock_guard lock(mutex_);
    if (!parallel_item_ || parallel_item_->req.type != OpType::Copy ||
        (task_id && parallel_item_->seq != task_id)) return {};
    return parallel_copy_;
}

namespace {
constexpr size_t kWindow = 8;
constexpr unsigned kBypassLimit = 4;
constexpr uint64_t kShortBytes = 1024 * 1024;

struct Footprint {
    std::vector<std::wstring> paths;
    std::vector<std::wstring> volumes;
    unsigned priority = 0; // short mutation, small copy, bulk copy
    bool files_only = true;
};

bool Overlap(std::wstring_view a, std::wstring_view b) {
    if (a.size() > b.size()) std::swap(a, b);
    if (a.size() != b.size() && !a.ends_with(L'\\') && b[a.size()] != L'\\') return false;
    const auto n = static_cast<int>(a.size());
    return CompareStringOrdinal(a.data(), n, b.data(), n, TRUE) == CSTR_EQUAL;
}

// Resolve mounted volumes and aliases through an open handle. Drive letters
// alone do not establish independence. Never probe UNC providers here.
std::wstring Resolve(const std::wstring& value, Footprint& footprint, BY_HANDLE_FILE_INFORMATION& info) {
    const auto plain = path::StripExtendedPathPrefix(value);
    if (!value.starts_with(L"\\\\?\\Volume{") && (plain.size() < 3 || plain[1] != L':' ||
        plain[2] != L'\\' || GetDriveTypeW(plain.substr(0, 3).c_str()) != DRIVE_FIXED)) return {};
    const auto handle = CreateFileW(value.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return {};
    std::wstring canonical(32768, L'\0');
    const auto n = GetFinalPathNameByHandleW(handle, canonical.data(), static_cast<DWORD>(canonical.size()),
        FILE_NAME_NORMALIZED | VOLUME_NAME_GUID);
    const bool valid = n && n < canonical.size() && GetFileInformationByHandle(handle, &info);
    CloseHandle(handle);
    if (!valid) return {};
    canonical.resize(n);
    const auto end = canonical.find(L"}\\");
    if (end == std::wstring::npos || !canonical.starts_with(L"\\\\?\\Volume{")) return {};
    footprint.volumes.push_back(canonical.substr(0, end + 1));
    return canonical;
}

std::optional<Footprint> Inspect(const OpRequest& request, bool active) {
    Footprint result;
    if (IsDeleteOperation(request.type) || request.type == OpType::Rename) {
        const auto& source = request.sources.front();
        if (!path::IsValidFileName(std::filesystem::path(source).filename().wstring())) return {};
        BY_HANDLE_FILE_INFORMATION info{};
        auto input = Resolve(source, result, info);
        if (input.empty()) return {};
        const auto attributes = GetFileAttributesW(source.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES ||
            (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
            info.nNumberOfLinks != 1) return {};
        if (request.type == OpType::Rename) {
            // A collision prompt can revise the leaf. Reserve the whole
            // parent, and never schedule a known replacement out of order.
            const auto parent = pulse::path::ParentDirectory(input);
            const auto target = parent / request.new_name;
            if (GetFileAttributesW(target.c_str()) != INVALID_FILE_ATTRIBUTES ||
                GetLastError() != ERROR_FILE_NOT_FOUND) return {};
            result.paths.push_back(parent.wstring());
        } else {
            result.paths.push_back(std::move(input));
        }
        return result;
    }
    const bool copying = request.type == OpType::Copy;
    const auto dir = copying ? request.dest_dir : pulse::path::ParentDirectory(request.sources.front()).wstring();
    BY_HANDLE_FILE_INFORMATION info{};
    auto destination = Resolve(dir, result, info);
    if (destination.empty() || !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return {};
    if (!destination.ends_with(L'\\')) destination += L'\\';
    uint64_t bytes = 0;
    for (const auto& source : request.sources) {
        const auto leaf = std::filesystem::path(source).filename().wstring();
        if (!path::IsValidFileName(leaf)) return {};
        if (copying) {
            auto input = Resolve(source, result, info);
            if (input.empty()) return {};
            const auto attributes = GetFileAttributesW(source.c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES || attributes & FILE_ATTRIBUTE_REPARSE_POINT) return {};
            result.paths.push_back(std::move(input));
            if (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) result.files_only = false;
            bytes += info.nFileSizeHigh ? kShortBytes + 1 : info.nFileSizeLow;
        }
        auto target = destination + leaf;
        const auto target_attributes = GetFileAttributesW(target.c_str());
        if (target_attributes != INVALID_FILE_ATTRIBUTES) {
            if (!copying || (target_attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return {};
            auto existing = Resolve(target, result, info);
            if (existing.empty() || Overlap(result.paths.back(), existing)) return {};
            if (!active || (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) result.files_only = false;
            result.paths.push_back(std::move(existing));
        } else if (GetLastError() != ERROR_FILE_NOT_FOUND) return {};
        result.paths.push_back(std::move(target));
    }
    if (copying) result.priority = result.files_only && bytes <= kShortBytes ? 1 : 2;
    return result;
}

bool Independent(const Footprint& task, const Footprint& earlier, bool parallel) {
    if (task.priority && (!task.files_only || !earlier.files_only)) return false;
    if (parallel && task.priority) {
        for (const auto& a : task.volumes)
            for (const auto& b : earlier.volumes)
                if (CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL) return false;
    }
    for (const auto& a : task.paths)
        for (const auto& b : earlier.paths)
            if (Overlap(a, b)) return false;
    return true;
}
} // namespace

bool OpsManager::SingleSelectionDelete(const OpRequest& req) {
    return (req.type == OpType::RecycleDelete || req.type == OpType::RealDelete) &&
        req.delete_origin == DeleteOrigin::Selection && !req.is_undo && !req.duplicate_batch &&
        req.delete_targets.empty() && req.sources.size() == 1;
}

bool OpsManager::Schedulable(const QueueItem& item) {
    const auto& req = item.req;
    if (!item.open_path.empty() || item.recovery_sequence || item.lock_retry || item.elevated_retry ||
        !item.retry_transfer_plan.empty() || req.is_undo || req.undo_group || req.folder_metadata ||
        req.folder_action != FolderAction::None || req.link_migration_completed || req.sources.empty() ||
        (req.name_input && req.name_input->retry_anchor.Valid())) return false;
    if (req.type == OpType::Copy) return req.sources.size() <= 32;
    if (SingleSelectionDelete(req)) return true;
    if (req.type == OpType::Rename)
        return req.sources.size() == 1 && !path::IsDriveRootPath(req.sources.front()) &&
            path::IsValidFileName(req.new_name);
    return (req.type == OpType::CreateFolder || req.type == OpType::CreateTextFile) && req.sources.size() == 1;
}

// Bound lookahead and starvation. Never hold the UI's mutex across filesystem
// calls. A retry or undo may have been pushed ahead of the snapshot meanwhile.
size_t OpsManager::SelectTask(std::unique_lock<std::mutex>& lock, bool parallel) {
    const size_t fallback = parallel ? SIZE_MAX : 0;
    // Either worker can be the first to finish. Validate against the same
    // occupied slot again after the unlocked filesystem inspection.
    const auto& occupied = active_item_ ? active_item_ : parallel_item_;
    if (parallel && (!occupied || occupied->req.type != OpType::Copy || !Schedulable(*occupied)))
        return fallback;
    std::vector<std::pair<uint64_t, OpRequest>> snapshot;
    if (parallel) snapshot.emplace_back(occupied->seq, occupied->req);
    const bool owner_beside_copy = parallel && parallel_item_.has_value();
    for (const auto& item : queue_) {
        if (snapshot.size() >= kWindow || item.bypasses >= kBypassLimit || !Schedulable(item)) break;
        // Only the owner beside a running copy may look past blocked
        // mutations. Copies never overtake them, even on another volume.
        if (!owner_beside_copy && (IsDeleteOperation(item.req.type) || item.req.type == OpType::Rename)) break;
        if (!snapshot.empty() && snapshot.back().second.type != OpType::Copy && item.req.type == OpType::Copy)
            break;
        snapshot.emplace_back(item.seq, item.req);
        if (!owner_beside_copy && item.req.type != OpType::Copy) break;
    }
    if (snapshot.size() < 2) return fallback;
    lock.unlock();
    std::vector<Footprint> earlier;
    unsigned best = 3;
    size_t selected = SIZE_MAX;
    for (size_t i = 0; i < snapshot.size() && !stopping_.load(); ++i) {
        auto task = Inspect(snapshot[i].second, parallel && !i);
        if (!task) break;
        if (!(parallel && !i) && task->priority < best &&
            std::all_of(earlier.begin(), earlier.end(), [&](const Footprint& other) {
                return Independent(*task, other, parallel && &other == &earlier.front());
            })) {
            best = task->priority;
            selected = i;
            if (!best) break;
        }
        earlier.push_back(std::move(*task));
    }
    lock.lock();
    if (selected == SIZE_MAX || !running_ || stopping_.load()) return fallback;
    if (parallel && (!occupied || occupied->seq != snapshot.front().first)) return fallback;
    const size_t index = selected - static_cast<size_t>(parallel);
    if (queue_.size() <= index) return fallback;
    for (size_t i = 0; i <= index; ++i)
        if (queue_[i].seq != snapshot[i + static_cast<size_t>(parallel)].first) return fallback;
    for (size_t i = 0; i < index; ++i) ++queue_[i].bypasses;
    return index;
}

void OpsManager::SchedulerThread() {
    const auto com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    uint64_t seen = 0;
    for (;;) {
        std::unique_lock lock(mutex_);
        scheduler_cv_.wait(lock, [&] {
            return !running_ || copy_handoff_ || (schedule_revision_ != seen && !queue_.empty() && active_item_);
        });
        if (!running_) {
            if (copy_handoff_) {
                copy_handoff_ = false;
                parallel_item_.reset();
            }
            break;
        }
        seen = schedule_revision_;
        QueueItem item;
        if (copy_handoff_) {
            item = *parallel_item_;
            copy_handoff_ = false;
        } else {
            const auto index = SelectTask(lock, true);
            if (index >= queue_.size()) continue;
            item = std::move(queue_[index]);
            queue_.erase(queue_.begin() + index);
            parallel_item_ = item;
        }
        ++schedule_revision_;
        if (item.req.type != OpType::Copy) {
            lock.unlock();
            if (!RecordOperationStart(item)) continue;
            CreateDuringCopy(std::move(item));
        } else {
            if (active_item_ && active_item_->req.type == OpType::Copy) {
                primary_copy_shared_ = true;
                SaveCopyRetryLocked(*this);
            }
            if (!parallel_copy_) {
                parallel_copy_ = std::make_shared<OpsManager>(record_undo_);
                parallel_copy_->scheduler_owner_ = this;
                parallel_copy_->next_conflict_token_ = uint64_t{1} << 63;
                parallel_copy_->running_ = true;
                parallel_copy_->notify_ = notify_;
            }
            auto& copy = *parallel_copy_;
            {
                std::lock_guard child_lock(copy.mutex_);
                copy.active_item_ = item;
                copy.verify_copies_.store(verify_copies_.load());
                copy.ui_hwnd_.store(ui_hwnd_.load());
            }
            lock.unlock();
            if (!RecordOperationStart(item)) continue;
            if (!copy.shell_owner_) copy.StartShellClient();
            copy.ExecuteFileOperation(item);
            CompleteParallelCopy(copy);
        }
        PersistJournal();
    }
    if (SUCCEEDED(com)) CoUninitialize();
}

void OpsManager::CompleteParallelCopy(OpsManager& copy) {
    {
        std::lock_guard lock(mutex_);
        std::lock_guard child_lock(copy.mutex_);
        auto done = copy.status_;
        done.completed_ops = ++status_.completed_ops;
        done.deletes_without_mutation = status_.deletes_without_mutation;
        SaveCopyRetryLocked(copy);
        // Only a pending owner retry needs the previous failure as its
        // current status. Other failures remain available in finished_tasks_.
        if (!status_.active && !lock_retry_ && !elevation_retry_) status_ = done;
        finished_tasks_.push_back(std::move(done));
        if (finished_tasks_.size() > 64) finished_tasks_.pop_front();
        copy.finished_tasks_.clear();
        for (auto& outcome : copy.transfer_outcomes_) transfer_outcomes_.push_back(std::move(outcome));
        copy.transfer_outcomes_.clear();
        for (auto& pending : copy.incomplete_transfers_) incomplete_transfers_.push_back(std::move(pending));
        if (incomplete_transfers_.size() > 16) incomplete_transfers_.pop_front();
        copy.incomplete_transfers_.clear();
        copy.active_item_.reset();
        parallel_item_.reset();
    }
    cv_.notify_one();
    if (notify_) notify_();
}

} // namespace pulse::ops

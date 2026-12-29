// SPDX-License-Identifier: Apache-2.0
#include "../common/path_parent.h"
#include "ops_manager_internal.h"
#include "produced_undo.h"
#include "transfer_hash.h"
#include "transfer_link_destinations.h"
#include "../common/file_name.h"
#include "../common/file_operation_error.h"
#include "../common/localization.h"
#include "../common/path_utils.h"
#include "../fs/drive_kind.h"
#include "../fs/fs_enum.h"
#include <array>
#include <filesystem>
#include <set>
#include <unordered_set>

namespace pulse::ops {

namespace {
std::wstring Parent(const std::wstring& name) { return path::ParentDirectory(name).wstring(); }
std::wstring Leaf(const std::wstring& path) { return std::filesystem::path(path).filename().wstring(); }
std::wstring Join(const std::wstring& parent, const std::wstring& name) {
    return (std::filesystem::path(parent) / name).wstring();
}
bool SamePath(std::wstring a, std::wstring b) {
    std::replace(a.begin(), a.end(), L'/', L'\\'); std::replace(b.begin(), b.end(), L'/', L'\\');
    return !_wcsicmp(a.c_str(), b.c_str());
}
bool SameNormalizedObjectPath(const std::wstring& a, const std::wstring& b) {
    if (a == b) return true;
    if (_wcsicmp(a.c_str(), b.c_str())) return false;
    // Folded names may denote different objects in a case-sensitive directory.
    FileIdentity left, right;
    return ReadPathFileIdentity(a, left) && left.Valid() && ReadPathFileIdentity(b, right) && left == right;
}
HRESULT CheckBatchRename(const OpRequest& req, const std::vector<FileObjectReference>& references,
    std::wstring& failed_path, const std::function<bool()>& cancelled) {
    const auto less = [](const std::wstring& a, const std::wstring& b) {
        return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_LESS_THAN;
    };
    std::set<std::wstring, decltype(less)> sources, targets;
    if (!req.new_names.empty() && req.new_names.size() != req.sources.size()) return E_INVALIDARG;
    for (size_t i = 0; i < req.sources.size(); ++i) {
        if (cancelled()) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
        const auto& name = req.new_names.empty() ? req.new_name : req.new_names[i];
        failed_path = req.sources[i];
        if (!path::IsValidFileName(name)) return HRESULT_FROM_WIN32(ERROR_INVALID_NAME);
        if (!references[i].identity.Valid()) return HRESULT_FROM_WIN32(ERROR_FILE_INVALID);
        const auto source = fs::NormalizePath(req.sources[i]);
        if (!sources.insert(source).second) return E_INVALIDARG;
        failed_path = Join(Parent(req.sources[i]), name);
        const auto target = fs::NormalizePath(failed_path);
        if (!targets.insert(target).second) return HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
        // An earlier rename can free this name. A later one cannot, including in a cycle.
        if (path::EqualInsensitive(source, target)) {
            FileIdentity existing;
            if (ReadPathFileIdentity(target, existing) && existing != references[i].identity)
                return HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
        } else if (!sources.contains(target) && GetFileAttributesW(target.c_str()) != INVALID_FILE_ATTRIBUTES) {
            return HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
        }
    }
    failed_path.clear();
    return S_OK;
}
std::vector<std::wstring> DestinationAndAncestors(const std::wstring& destination) {
    std::vector<std::wstring> paths;
    paths.push_back(fs::NormalizePath(destination));
    auto ancestor = path::ParentDirectory(paths.front());
    while (!ancestor.empty()) {
        paths.push_back(fs::NormalizePath(ancestor.wstring()));
        const auto next = path::ParentDirectory(ancestor);
        if (next == ancestor) break;
        ancestor = next;
    }
    return paths;
}
bool Metadata(const std::wstring& path, WIN32_FILE_ATTRIBUTE_DATA& value) {
    return GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &value) != FALSE;
}
bool PlainDirectory(const WIN32_FILE_ATTRIBUTE_DATA& value) {
    return (value.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(value.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT);
}
uint64_t Bytes(const WIN32_FILE_ATTRIBUTE_DATA& value) {
    return (static_cast<uint64_t>(value.nFileSizeHigh) << 32) | value.nFileSizeLow;
}

// Shell can report ERROR_NOT_SAME_DEVICE when the copy phase of a move
// cannot create the target. Check the directory right without creating a file.
bool MoveDestinationDenied(const TransferPlanEntry& entry) {
    const auto parent = Parent(entry.destination);
    if (!fs::DriveLetterOf(entry.source) || !fs::DriveLetterOf(parent) ||
        fs::IsRemoteLikeDrive(entry.source) || fs::IsRemoteLikeDrive(parent)) return false;
    const DWORD access = entry.directory ? FILE_ADD_SUBDIRECTORY : FILE_ADD_FILE;
    HANDLE directory = CreateFileW(parent.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (directory == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_ACCESS_DENIED;
    CloseHandle(directory);
    return false;
}
}

bool OpsManager::DispatchShellOperation(ipc::ShellOperationRequest request, ShellCompletion& result) {
    if (stopping_.load() || shell_cancel_requested_.load() || transfer_cancel_.load()) {
        result.cancelled = true;
        return true;
    }
    request.owner_hwnd = reinterpret_cast<uint64_t>(ui_hwnd_.load());
    request.elevation_authorized = shell_elevation_authorized_;
    shell_activity_tick_ = GetTickCount64();
    auto& client = OperationClient();
    const auto id = client.RunFileOperation(request, ShellOwner(), [this](uint32_t value) {
        current_req_id_.store(value);
    });
    if (!id) { result.hr = static_cast<uint32_t>(E_FAIL); return true; }
    if (transfer_pause_.load()) client.SetFileOperationPaused(id, true);
    if (stopping_.load() || shell_cancel_requested_.load() || transfer_cancel_.load()) client.Cancel(id);
    return WaitShellDone(id, result);
}

ConflictChoice OpsManager::WaitForRenameConflict(ConflictItemInfo info, std::wstring& name) {
    const auto cancelled = [&] { return stopping_.load() || lock_retry_cancel_.load() ||
        shell_cancel_requested_.load() || (info.link_confirmation && transfer_cancel_.load()); };
    {
        std::lock_guard lock(transfer_control_mutex_);
        info.token = next_conflict_token_++;
        info.still_valid = [this, token = info.token, link = info.link_confirmation] {
            std::lock_guard lock(transfer_control_mutex_);
            return pending_conflict_ && pending_conflict_->token == token &&
                !stopping_.load() && !lock_retry_cancel_.load() && !shell_cancel_requested_.load() &&
                (!link || !transfer_cancel_.load());
        };
        pending_conflict_ = info;
        resolved_conflict_token_ = 0;
    }
    SetStatus([](OpStatus& status) {
        status.phase = OpPhase::WaitingForConflict;
        status.summary = l10n::Get(l10n::StringId::OperationWaitingConflict);
    });
    std::unique_lock lock(transfer_control_mutex_);
    transfer_control_cv_.wait(lock, [&] { return cancelled() || resolved_conflict_token_ == info.token; });
    pending_conflict_.reset();
    name = std::move(resolved_conflict_name_);
    return cancelled() ? ConflictChoice::Cancel : resolved_conflict_choice_;
}

void OpsManager::RunBasicShellOperation(const OpRequest& req, uint64_t task_id,
    const FileIdentity* rename_identity, const std::vector<FileIdentity>* continuation_identities) {
    transfer_cancel_.store(stopping_.load() || lock_retry_cancel_.load());
    transfer_pause_.store(false);
    const bool creation = req.type == OpType::CreateFolder || req.type == OpType::CreateTextFile;
    HRESULT failure = S_OK;
    HRESULT first_failure = S_OK;
    std::wstring failed_path;
    std::wstring first_failed_path;
    bool cancelled = false;
    OpRequest completed = req;
    completed.sources.clear();
    completed.undo_produced_identities.clear();
    std::vector<std::wstring> destinations;
    std::vector<FileIdentity> identities;
    std::vector<FileObjectReference> references;
    std::vector<FileObjectReference> source_references;
    shell_progress_total_.store(req.sources.size());
    struct FinishProgress { OpsManager& owner; ~FinishProgress() { owner.shell_progress_total_.store(0); } } finish_progress{*this};
    if (req.sources.empty() || (req.type != OpType::BatchRename && req.sources.size() != 1)) failure = E_INVALIDARG;
    const auto stopping = [&] { return stopping_.load() || shell_cancel_requested_.load(); };
    if (!creation) for (const auto& source : req.sources) {
        if (stopping()) { cancelled = true; break; }
        source_references.push_back(FileObjectReference::Open(source));
    }
    if (!cancelled && req.type == OpType::BatchRename && !req.is_undo && SUCCEEDED(failure)) {
        failure = CheckBatchRename(req, source_references, failed_path, stopping);
        cancelled = failure == HRESULT_FROM_WIN32(ERROR_CANCELLED);
    }
    NameRetryAnchor anchor;
    if (!cancelled && req.name_input && req.sources.size() == 1 && (creation || req.type == OpType::Rename)) {
        anchor = creation ? NameRetryAnchor::Directory(fs::ParentPath(req.sources.front()))
            : NameRetryAnchor::Read(source_references.front().Get(), source_references.front().identity);
        if (req.name_input->retry_anchor.Valid() && !req.name_input->retry_anchor.Matches(anchor)) {
            failure = HRESULT_FROM_WIN32(ERROR_FILE_INVALID);
            failed_path = req.sources.front();
        }
    }
    for (size_t i = 0; !cancelled && i < req.sources.size(); ++i) {
        if (FAILED(failure)) {
            if (SUCCEEDED(first_failure)) { first_failure = failure; first_failed_path = failed_path; }
            if (req.type != OpType::BatchRename || !req.is_undo) break;
            failure = S_OK;
        }
        if (stopping_.load() || shell_cancel_requested_.load()) { cancelled = true; break; }
        shell_progress_base_.store(completed.sources.size());
        const auto name = req.type == OpType::BatchRename && i < req.new_names.size() ? req.new_names[i] : req.new_name;
        if (!creation && !path::IsValidFileName(name)) { failure = HRESULT_FROM_WIN32(ERROR_INVALID_NAME); break; }
        ipc::ShellOperationRequest operation;
        operation.kind = creation ? (req.type == OpType::CreateFolder ? ipc::ShellOperationKind::CreateFolder
            : ipc::ShellOperationKind::CreateFile) : ipc::ShellOperationKind::Rename;
        ipc::ShellOperationItem item;
        item.source = creation ? L"" : req.sources[i];
        item.destination = creation ? req.sources[i] : Join(Parent(req.sources[i]), name);
        // Some Shell providers map an existing directory to a generic failure.
        // Keep the host's fail-on-collision policy for races after this check.
        if (creation && req.name_input && GetFileAttributesW(item.destination.c_str()) != INVALID_FILE_ATTRIBUTES) {
            failure = HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
            failed_path = item.destination;
            break;
        }
        if (!creation) {
            if (req.is_undo) {
                if (i >= req.undo_produced_identities.size() || !req.undo_produced_identities[i].Valid()) { failure = E_ACCESSDENIED; break; }
                item.expected_identity = req.undo_produced_identities[i];
            }
            else if (rename_identity) item.expected_identity = *rename_identity;
            else if (continuation_identities && i < continuation_identities->size()) item.expected_identity = (*continuation_identities)[i];
            else item.expected_identity = source_references[i].identity;
        }
        if (req.type == OpType::Rename && !req.is_undo) {
            WIN32_FILE_ATTRIBUTE_DATA source{}, target{};
            const auto is_file = [](const auto& data) {
                return !(data.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
            };
            while (Metadata(item.destination, target) &&
                !SameNormalizedObjectPath(fs::NormalizePath(item.source), fs::NormalizePath(item.destination)) &&
                Metadata(item.source, source)) {
                if (!is_file(target) || !is_file(source)) {
                    if (req.name_input) {
                        failure = HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
                        failed_path = item.destination;
                    }
                    break;
                }
                auto target_reference = FileObjectReference::Open(item.destination);
                if (!item.expected_identity.Valid() || !target_reference.identity.Valid() ||
                    item.expected_identity == target_reference.identity) {
                    failure = HRESULT_FROM_WIN32(ERROR_FILE_INVALID);
                    failed_path = item.destination;
                    break;
                }
                ConflictItemInfo info;
                info.task_id = task_id;
                info.rename = true;
                info.name_input = completed.name_input;
                info.source = item.source;
                info.destination = item.destination;
                info.source_size = Bytes(source);
                info.destination_size = Bytes(target);
                info.source_modified = source.ftLastWriteTime;
                info.destination_modified = target.ftLastWriteTime;
                std::wstring revised;
                const auto choice = WaitForRenameConflict(std::move(info), revised);
                if (choice == ConflictChoice::Replace) {
                    operation.kind = ipc::ShellOperationKind::Move;
                    operation.collision = ipc::ShellCollisionPolicy::Replace;
                    item.expected_destination_identity = target_reference.identity;
                } else if (choice == ConflictChoice::KeepBoth) {
                    operation.collision = ipc::ShellCollisionPolicy::KeepBoth;
                } else if (choice == ConflictChoice::EditName && completed.name_input) {
                    if (revised == Leaf(item.source)) { cancelled = true; break; }
                    FileIdentity current;
                    if (!ReadPathFileIdentity(item.source, current) || current != item.expected_identity) {
                        failure = HRESULT_FROM_WIN32(ERROR_FILE_INVALID);
                        failed_path = item.source;
                        break;
                    }
                    auto input = std::make_shared<NameInput>(*completed.name_input);
                    input->text = revised;
                    completed.name_input = std::move(input);
                    completed.new_name = revised;
                    item.destination = Join(Parent(item.source), revised);
                } else {
                    cancelled = true;
                    break;
                }
                SetStatus([&](OpStatus& status) {
                    if (choice == ConflictChoice::EditName && active_item_ && active_item_->seq == task_id) {
                        active_item_->req.new_name = completed.new_name;
                        active_item_->req.name_input = completed.name_input;
                    }
                    status.phase = OpPhase::Running;
                    status.summary = l10n::Get(l10n::StringId::Rename);
                });
                if (choice != ConflictChoice::EditName) break;
            }
            if (cancelled || FAILED(failure)) break;
        }
        operation.items.push_back(item);
        const bool renaming = operation.kind == ipc::ShellOperationKind::Rename;
        ShellCompletion result;
        if (!DispatchShellOperation(std::move(operation), result)) return;
        cancelled = result.cancelled;
        failure = static_cast<HRESULT>(result.hr);
        failed_path = result.failed_path;
        const auto found = std::find_if(result.shell_items.begin(), result.shell_items.end(), [&](const auto& value) {
            return SamePath(value.source, item.source) && SUCCEEDED(value.hr) && !value.skipped;
        });
        if (found != result.shell_items.end()) {
            auto destination = fs::NormalizePath(found->destination);
            if (destination == fs::NormalizePath(item.destination)) destination = item.destination;
            else if (!creation) {
                const auto sibling = Join(Parent(item.destination), Leaf(destination));
                if (fs::NormalizePath(sibling) == destination) destination = sibling;
            }
            auto reference = FileObjectReference::Open(destination);
            if (renaming && source_references[i].Get()) {
                // Bind Undo to the original object, even on volumes whose IDs change on rename.
                FileIdentity current;
                if (!ReadFileIdentity(source_references[i].Get(), current) || !current.Valid() ||
                    reference.identity != current) {
                    failure = HRESULT_FROM_WIN32(ERROR_FILE_INVALID);
                    failed_path = destination;
                    continue;
                }
            }
            if (req.folder_metadata && req.type == OpType::CreateFolder) {
                HANDLE folder = CreateFileW(found->destination.c_str(), FILE_WRITE_ATTRIBUTES,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                    FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
                if (folder == INVALID_HANDLE_VALUE) failure = HRESULT_FROM_WIN32(GetLastError());
                else {
                    if (!reference.Matches(folder) || !SetFileInformationByHandle(folder, FileBasicInfo,
                        const_cast<FILE_BASIC_INFO*>(&*req.folder_metadata), sizeof(FILE_BASIC_INFO)))
                        failure = HRESULT_FROM_WIN32(GetLastError() ? GetLastError() : ERROR_FILE_INVALID);
                    CloseHandle(folder);
                }
            }
            completed.sources.push_back(req.sources[i]);
            if (req.is_undo) completed.undo_produced_identities.push_back(item.expected_identity);
            destinations.push_back(std::move(destination));
            identities.push_back(reference.identity);
            references.push_back(std::move(reference));
        } else if (SUCCEEDED(failure) && !cancelled) failure = E_FAIL;
        if (FAILED(failure) && !cancelled && found == result.shell_items.end()) {
            QueueItem retry;
            retry.seq = task_id; retry.req = req;
            if (req.type == OpType::Rename) {
                retry.req.new_name = completed.new_name;
                retry.req.name_input = completed.name_input;
            }
            retry.req.sources.erase(retry.req.sources.begin(), retry.req.sources.begin() + i);
            if (req.type == OpType::BatchRename && retry.req.new_names.size() >= i)
                retry.req.new_names.erase(retry.req.new_names.begin(), retry.req.new_names.begin() + i);
            if (!creation) retry.retry_source_references.assign(source_references.begin() + i, source_references.end());
            if (req.type == OpType::Rename && source_references[i].Get()) {
                retry.retry_rename_identity = true; retry.rename_source_id = source_references[i].identity;
            }
            const auto locks = creation ? LockReport{} :
                CaptureLockedFailure(retry, failure, failed_path, [&] { return stopping_.load(); });
            if (locks.owners.empty() && !IsLockFailure(failure)) CaptureElevationFailure(retry, failure, failed_path);
            SetStatus([&](OpStatus& status) {
                status.locked_path = locks.path; status.lock_owners = locks.owners;
                status.lock_retry_available = lock_retry_.has_value();
            });
        }
        SetStatus([&](OpStatus& status) { status.completed_items = completed.sources.size(); });
        if (cancelled) break;
    }
    if (FAILED(first_failure)) { failure = first_failure; failed_path = first_failed_path; }
    if (!completed.sources.empty()) PushUndo(completed, &destinations, &identities, &references);
    SetStatus([&](OpStatus& status) {
        if (!cancelled && completed.sources.empty() && IsNameCollision(failure) && req.name_input) {
            auto retry = req;
            retry.new_name = completed.new_name;
            retry.name_input = completed.name_input;
            CaptureNameConflictLocked(retry, task_id, anchor);
        }
        status.task_id = task_id; status.active = false; ++status.completed_ops;
        status.phase = cancelled ? OpPhase::Cancelled : FAILED(failure) ? OpPhase::Failed : OpPhase::Completed;
        status.failure_hr = cancelled ? S_OK : failure;
        status.failed_path = failed_path;
        status.last_error = FAILED(failure) && !cancelled ? format::FileOperationErrorText(failure) : L"";
        status.summary = cancelled ? l10n::Get(l10n::StringId::OperationCancelled)
            : FAILED(failure) ? status.last_error : l10n::Get(l10n::StringId::OpCompleted);
        status.percent = SUCCEEDED(failure) && !cancelled ? 100.0f : -1.0f;
    });
}

void OpsManager::RunTransfer(const OpRequest& req, uint64_t task_id,
    const std::vector<TransferPlanEntry>& prior_plan) {
    const bool verify = req.type == OpType::Copy && verify_copies_.load();
    transfer_active_.store(true);
    transfer_cancel_.store(stopping_.load() || lock_retry_cancel_.load());
    transfer_pause_.store(false);
    shell_bytes_base_.store(0);
    shell_cancel_requested_.store(transfer_cancel_.load());
    struct Finish { OpsManager& owner; ~Finish() {
        owner.transfer_active_.store(false); owner.shell_progress_total_.store(0);
        std::lock_guard lock(owner.transfer_control_mutex_); owner.pending_conflict_.reset();
    }} finish{*this};
    const auto cancelled = [&] { return stopping_.load() || transfer_cancel_.load() || shell_cancel_requested_.load(); };
    SetStatus([&](OpStatus& status) {
        status.type = req.type; status.task_id = task_id; status.active = true; status.phase = OpPhase::Scanning;
        status.source_label = req.sources.empty() ? L"" : req.sources.front(); status.destination_label = req.dest_dir;
        status.percent = -1.0f; status.total_items = status.completed_items = 0;
        status.total_bytes = status.transferred_bytes = 0; status.bytes_per_second = status.peak_bytes_per_second = 0;
        status.eta_seconds = 0; status.last_error.clear(); status.failure_hr = S_OK;
        shell_transfer_rate_.Reset(GetTickCount64(), 0);
        status.summary = l10n::Format(l10n::StringId::OperationPreparingFormat,
            l10n::Get(req.type == OpType::Copy ? l10n::StringId::Copy : l10n::StringId::OperationMove).c_str());
    });
    if (req.link_migration_completed) {
        RunLinkMigration(req);
        return;
    }
    struct Work {
        TransferPlanEntry entry;
        bool conflict = false;
        bool preexisting = false;
        ConflictChoice choice = ConflictChoice::KeepBoth;
        WIN32_FILE_ATTRIBUTE_DATA target{};
        FileObjectReference target_identity;
        std::optional<LONGLONG> target_change;
    };
    std::vector<Work> work;
    struct MergedDirectory {
        TransferPlanEntry entry;
        FileObjectReference target_identity;
    };
    std::vector<MergedDirectory> merged_directories;
    HRESULT failure = S_OK;
    std::wstring failed_path;
    const auto fail = [&](DWORD code, const std::wstring& path) { failure = HRESULT_FROM_WIN32(code); failed_path = path; };
    const auto record_merge = [&](const TransferPlanEntry& entry) {
        if (req.type != OpType::Move) return true;
        auto target = FileObjectReference::Open(entry.destination);
        if (!target.identity.Valid() || target.identity == entry.source_identity.identity) {
            fail(ERROR_FILE_INVALID, entry.destination);
            return false;
        }
        merged_directories.push_back({entry, std::move(target)});
        return true;
    };
    std::function<bool(const std::wstring&)> prepare_parent;
    prepare_parent = [&](const std::wstring& directory) {
        WIN32_FILE_ATTRIBUTE_DATA metadata{};
        if (Metadata(directory, metadata)) {
            if (metadata.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return true;
            fail(ERROR_DIRECTORY, directory); return false;
        }
        const DWORD error = GetLastError();
        const auto parent = Parent(directory);
        if ((error != ERROR_PATH_NOT_FOUND && error != ERROR_FILE_NOT_FOUND) || directory.empty() || parent == directory) {
            fail(error, directory); return false;
        }
        if (!prepare_parent(parent)) return false;
        ipc::ShellOperationRequest operation;
        operation.kind = ipc::ShellOperationKind::CreateFolder;
        operation.items.push_back({L"", directory, {}, {}});
        ShellCompletion result;
        if (!DispatchShellOperation(std::move(operation), result)) { failure = E_ABORT; return false; }
        if (result.cancelled) transfer_cancel_.store(true);
        if (FAILED(static_cast<HRESULT>(result.hr))) {
            failure = static_cast<HRESULT>(result.hr); failed_path = directory; return false;
        }
        return !cancelled();
    };
    TransferLinkDestinations links;
    std::function<void(const std::wstring&, const std::wstring&)> plan;
    plan = [&](const std::wstring& source, const std::wstring& target) {
        if (cancelled() || FAILED(failure)) return;
        WIN32_FILE_ATTRIBUTE_DATA from{}, to{};
        if (!Metadata(source, from)) { fail(GetLastError(), source); return; }
        const bool exists = Metadata(target, to);
        const DWORD target_error = exists ? ERROR_SUCCESS : GetLastError();
        if (!exists && target_error != ERROR_FILE_NOT_FOUND && target_error != ERROR_PATH_NOT_FOUND) {
            fail(target_error, target); return;
        }
        TransferPlanEntry entry;
        entry.source = source; entry.destination = target;
        entry.directory = (from.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        entry.reparse = (from.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
        entry.bytes = entry.directory ? 0 : Bytes(from); entry.modified = from.ftLastWriteTime;
        // Optional during ordinary work; required only when continuing an old request.
        entry.source_identity = FileObjectReference::Open(source);
        const bool same_object = exists &&
            SameNormalizedObjectPath(fs::NormalizePath(source), fs::NormalizePath(target));
        const bool merge = PlainDirectory(from) && exists && (to.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !same_object;
        if (!links.Inspect(merge ? target : Parent(target)) ||
            (PlainDirectory(from) && links.ContainsDirectory(entry.source_identity.identity))) {
            fail(ERROR_FILE_INVALID, target);
            return;
        }
        if (merge) {
            if (!record_merge(entry)) return;
            try {
                fs::DirectoryEnumerator cursor(source);
                fs::DirEntry child;
                while (SUCCEEDED(failure) && cursor.Next(child, cancelled) == fs::DirectoryRead::Entry)
                    plan(Join(source, child.name), Join(target, child.name));
            } catch (const fs::EnumerationError& error) { fail(error.Code(), source); }
            return;
        }
        if (same_object && req.type == OpType::Move) return;
        Work next{entry, exists && !same_object, exists, ConflictChoice::KeepBoth, to, {}};
        if (next.conflict) {
            next.target_identity = FileObjectReference::Open(target);
            FILE_BASIC_INFO basic{};
            if (next.target_identity.Get() && GetFileInformationByHandleEx(next.target_identity.Get(),
                FileBasicInfo, &basic, sizeof(basic))) next.target_change = basic.ChangeTime.QuadPart;
        }
        if (next.conflict && !req.is_undo && next.target_identity.identity != entry.source_identity.identity &&
            !(to.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
            !links.InspectFile(target, next.target_identity.Get(), to.dwFileAttributes)) {
            fail(ERROR_FILE_INVALID, target);
            return;
        }
        next.choice = req.collision_policy == CollisionPolicy::Replace && next.conflict
            ? ConflictChoice::Replace : ConflictChoice::KeepBoth;
        work.push_back(std::move(next));
    };
    if (req.sources.empty() || req.dest_dir.empty()) failure = E_INVALIDARG;
    if (SUCCEEDED(failure)) {
        if (!prior_plan.empty()) {
            for (const auto& entry : prior_plan) {
                if (FAILED(failure) || cancelled()) break;
                const auto current = FileObjectReference::Open(entry.source);
                WIN32_FILE_ATTRIBUTE_DATA metadata{};
                if (!entry.source_identity.Matches(current.Get()) || !Metadata(entry.source, metadata) ||
                    (!entry.directory && (Bytes(metadata) != entry.bytes ||
                        CompareFileTime(&entry.modified, &metadata.ftLastWriteTime)))) {
                    fail(ERROR_FILE_INVALID, entry.source); break;
                }
                plan(entry.source, entry.destination);
            }
        } else {
            const auto destination_paths = DestinationAndAncestors(req.dest_dir);
            for (size_t i = 0; i < req.sources.size(); ++i) {
                if (FAILED(failure) || cancelled()) break;
                const auto& source = req.sources[i];
                if (source.empty()) { fail(ERROR_INVALID_PARAMETER, source); break; }
                const auto target = req.type == OpType::Move && req.is_undo && i < req.new_names.size()
                    ? req.new_names[i] : Join(req.dest_dir, Leaf(source));
                if (req.is_undo) {
                    FileIdentity current;
                    if (i >= req.undo_produced_identities.size() || !ReadPathFileIdentity(source, current) ||
                        current != req.undo_produced_identities[i]) { fail(ERROR_FILE_INVALID, source); break; }
                    if (std::find(req.undo_cleanup_directories.begin(), req.undo_cleanup_directories.end(), source) !=
                        req.undo_cleanup_directories.end()) {
                        WIN32_FILE_ATTRIBUTE_DATA destination{};
                        if (!Metadata(target, destination) || !(destination.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                            fail(ERROR_PATH_NOT_FOUND, target); break;
                        }
                        TransferPlanEntry cleanup;
                        cleanup.source = source; cleanup.destination = target; cleanup.directory = true;
                        cleanup.source_identity = FileObjectReference::Open(source);
                        if (!record_merge(cleanup)) break;
                        continue;
                    }
                    if (!prepare_parent(Parent(target))) break;
                }
                const auto normalized_source = fs::NormalizePath(source);
                if (std::any_of(destination_paths.begin(), destination_paths.end(), [&](const auto& destination) {
                        return SameNormalizedObjectPath(normalized_source, destination);
                    })) {
                    fail(ERROR_INVALID_PARAMETER, target); break;
                }
                plan(source, target);
            }
        }
    }
    if (SUCCEEDED(failure) && !cancelled() && links.First()) {
        ConflictItemInfo confirmation;
        confirmation.task_id = task_id;
        confirmation.link_confirmation = true;
        confirmation.link_impact = *links.First();
        std::wstring unused;
        if (WaitForRenameConflict(std::move(confirmation), unused) != ConflictChoice::Continue)
            transfer_cancel_.store(true);
        else if (!links.Pin(failed_path, req.type == OpType::Move)) failure = HRESULT_FROM_WIN32(ERROR_FILE_INVALID);
    }
    if (SUCCEEDED(failure) && !cancelled() && !req.is_undo && !work.empty() && prior_plan.empty() &&
        GetFileAttributesW(req.dest_dir.c_str()) == INVALID_FILE_ATTRIBUTES) {
        const DWORD error = GetLastError();
        if (error == ERROR_PATH_NOT_FOUND || error == ERROR_FILE_NOT_FOUND) prepare_parent(req.dest_dir);
        else fail(error, req.dest_dir);
    }
    const bool plan_complete = SUCCEEDED(failure) && !cancelled();
    if (plan_complete && req.is_undo && req.type == OpType::Move && !merged_directories.empty()) {
        UndoEntry remaining;
        const auto retain = [&](const TransferPlanEntry& entry) {
            if (!entry.source_identity.Get()) { fail(ERROR_FILE_INVALID, entry.source); return; }
            remaining.sources.push_back(entry.destination); remaining.destinations.push_back(entry.source);
            remaining.produced_identities.push_back(entry.source_identity.identity);
            remaining.produced_references.push_back(entry.source_identity);
        };
        for (const auto& item : work) retain(item.entry);
        for (const auto& directory : merged_directories) {
            retain(directory.entry); remaining.cleanup_directories.push_back(directory.entry.source);
        }
        if (SUCCEEDED(failure)) {
            std::lock_guard lock(mutex_);
            if (req.undo_revision != undo_revision_ || undo_.empty()) failure = E_ACCESSDENIED;
            else {
                auto& history = undo_.back();
                history.sources = std::move(remaining.sources); history.destinations = std::move(remaining.destinations);
                history.produced_identities = std::move(remaining.produced_identities);
                if (history.session_only) history.produced_references = std::move(remaining.produced_references);
                else history.produced_references.clear();
                history.cleanup_directories = std::move(remaining.cleanup_directories);
            }
        }
    }
    size_t first_conflict = work.size();
    if (plan_complete && req.collision_policy == CollisionPolicy::System) {
        first_conflict = static_cast<size_t>(std::stable_partition(work.begin(), work.end(),
            [](const Work& item) { return !item.conflict; }) - work.begin());
    }
    const auto resolve_conflicts = [&] {
        ConflictItemInfo info;
        info.task_id = task_id;
        for (size_t i = first_conflict; i < work.size(); ++i) {
            const auto& item = work[i];
            info.rows.push_back({i + 1, item.entry.source, item.entry.destination, item.entry.bytes, Bytes(item.target),
                item.entry.modified, item.target.ftLastWriteTime, item.entry.directory,
                (item.target.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0, item.entry.reparse,
                (item.target.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0});
        }
        if (!info.rows.empty()) {
            const auto& first = info.rows.front();
            info.source = first.source; info.destination = first.destination;
            info.source_size = first.source_size; info.destination_size = first.destination_size;
            info.source_modified = first.source_modified; info.destination_modified = first.destination_modified;
            info.source_is_directory = first.source_is_directory; info.destination_is_directory = first.destination_is_directory;
            info.remaining = info.rows.size();
            {
                std::lock_guard lock(transfer_control_mutex_);
                info.token = next_conflict_token_++;
                info.still_valid = [this, token = info.token] {
                    std::lock_guard lock(transfer_control_mutex_);
                    return pending_conflict_ && pending_conflict_->token == token && !transfer_cancel_.load() && !stopping_.load();
                };
                pending_conflict_ = info; resolved_conflict_token_ = 0; resolved_conflict_rows_.clear();
            }
            SetStatus([&](OpStatus& status) {
                status.phase = OpPhase::WaitingForConflict;
                status.summary = l10n::Get(l10n::StringId::OperationWaitingConflict);
            });
            std::unique_lock lock(transfer_control_mutex_);
            transfer_control_cv_.wait(lock, [&] { return cancelled() || resolved_conflict_token_ == info.token; });
            if (!cancelled()) {
                if (!resolved_conflict_rows_.empty()) {
                    for (const auto& row : resolved_conflict_rows_) work[row.row_id - 1].choice = row.choice;
                } else {
                    for (const auto& row : info.rows) work[row.row_id - 1].choice = resolved_conflict_choice_;
                    if (resolved_conflict_choice_ == ConflictChoice::Cancel) transfer_cancel_.store(true);
                }
            }
            pending_conflict_.reset(); resolved_conflict_rows_.clear();
        }
    };
    TransferOutcome outcome;
    outcome.task_id = task_id; outcome.type = req.type; outcome.plan_complete = plan_complete;
    OpRequest completed = req; completed.sources.clear(); completed.undo_produced_identities.clear();
    std::vector<std::wstring> destinations;
    std::vector<FileIdentity> identities;
    std::vector<FileObjectReference> references;
    shell_progress_total_.store(work.size());
    uint64_t completed_bytes = 0;
    SetStatus([&](OpStatus& status) {
        for (const auto& item : work) if (item.choice != ConflictChoice::Skip) status.total_bytes += item.entry.bytes;
    });
    size_t processed = 0;
    std::vector<TransferPlanEntry> unstarted;
    std::vector<ProducedVersion> versions;
    std::vector<uint8_t> verification_buffer;
    const auto remember_product = [&](const std::wstring& destination, bool replaced) {
        auto reference = FileObjectReference::Open(destination);
        auto identity = replaced ? FileIdentity{} : reference.identity;
        // A later conflict may keep this task open while a user edits an earlier copy.
        if (req.type == OpType::Copy && identity.Valid()) {
            auto& version = versions.emplace_back();
            // Some providers require explicit attribute access on a second handle.
            if (!ReadProducedVersion(reference.Get(), version) && !ReadProducedVersion(destination, identity, version))
                identity = {};
        }
        identities.push_back(identity);
        references.push_back(std::move(reference));
    };
    const auto record_completion = [&](const Work& item, const ipc::ShellOperationItemResult& output,
        const FileIdentity& source_identity, TransferItemResult& state) {
        state.destination = output.destination; state.destination_committed = true;
        state.source_removed = req.type == OpType::Move; state.state = TransferItemState::Completed;
        completed.sources.push_back(item.entry.source); destinations.push_back(output.destination);
        if (req.is_undo) completed.undo_produced_identities.push_back(source_identity);
        remember_product(output.destination, item.preexisting && item.choice == ConflictChoice::Replace);
        ++processed;
    };
    const auto record_bytes = [&](const std::vector<ipc::ShellOperationItemResult>& outputs) {
        for (const auto& output : outputs) {
            WIN32_FILE_ATTRIBUTE_DATA metadata{};
            if (SUCCEEDED(output.hr) && !output.skipped && Metadata(output.destination, metadata) &&
                !(metadata.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) completed_bytes += Bytes(metadata);
        }
        SetStatus([&](OpStatus& status) {
            status.transferred_bytes = (std::max)(status.transferred_bytes, completed_bytes);
            status.total_bytes = (std::max)(status.total_bytes, status.transferred_bytes);
        });
    };
    const auto retryable_failure = [](const Work& item, HRESULT error, bool interrupted) {
        if (!item.entry.source_identity.Get()) return false;
        const bool untouched_cancel = interrupted && !item.entry.directory && !item.preexisting &&
            GetFileAttributesW(item.entry.destination.c_str()) == INVALID_FILE_ATTRIBUTES &&
            (GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND);
        const auto code = format::FileOperationMessageCode(error);
        return IsLockFailure(error) || code == ERROR_ACCESS_DENIED || code == ERROR_PRIVILEGE_NOT_HELD ||
            code == ERROR_ELEVATION_REQUIRED || untouched_cancel;
    };
    const auto can_batch = [](const Work& item) {
        const auto& entry = item.entry;
        return !item.preexisting && !entry.directory && !entry.reparse && entry.source_identity.identity.Valid() &&
            entry.source.size() <= ipc::kShellCopyBatchPathLength && entry.destination.size() <= ipc::kShellCopyBatchPathLength;
    };
    const auto wait_if_paused = [&] {
        if (!transfer_pause_.load()) return;
        std::unique_lock lock(transfer_control_mutex_);
        transfer_control_cv_.wait(lock, [&] { return !transfer_pause_.load() || cancelled(); });
    };
    for (size_t i = 0; i < work.size(); ++i) {
        auto& item = work[i];
        const auto& entry = item.entry;
        TransferItemResult state{entry.source, entry.destination, entry.directory, entry.reparse};
        wait_if_paused();
        if (i == first_conflict && SUCCEEDED(failure) && !cancelled()) {
            resolve_conflicts();
            SetStatus([&](OpStatus& status) {
                for (size_t j = first_conflict; j < work.size(); ++j)
                    if (work[j].choice == ConflictChoice::Skip) status.total_bytes -= work[j].entry.bytes;
                status.total_bytes = (std::max)(status.total_bytes, completed_bytes);
            });
            // Resolving a conflict must not resume a transfer paused while the prompt was open.
            wait_if_paused();
        }
        if (FAILED(failure) || cancelled()) {
            // A scan failure only describes a prefix, never a resumable request.
            if (plan_complete && entry.source_identity.Get()) unstarted.push_back(entry);
            outcome.items.push_back(std::move(state)); continue;
        }
        shell_progress_base_.store(processed);
        shell_bytes_base_.store(completed_bytes);
        SetStatus([&](OpStatus& status) {
            status.phase = transfer_pause_.load() ? OpPhase::Paused : OpPhase::Running;
            status.total_items = work.size(); status.completed_items = processed;
            status.current_item = entry.source; status.summary = entry.source;
        });
        if (item.choice == ConflictChoice::Skip) {
            state.state = TransferItemState::Skipped; ++processed; outcome.items.push_back(std::move(state)); continue;
        }
        if (cancelled()) { unstarted.push_back(entry); outcome.items.push_back(std::move(state)); continue; }
        ipc::ShellOperationRequest operation;
        operation.kind = req.type == OpType::Move ? ipc::ShellOperationKind::Move : ipc::ShellOperationKind::Copy;
        operation.collision = req.is_undo ? ipc::ShellCollisionPolicy::Fail
            : item.choice == ConflictChoice::Replace ? ipc::ShellCollisionPolicy::Replace : ipc::ShellCollisionPolicy::KeepBoth;
        if (req.type == OpType::Copy && !req.is_undo && !shell_elevation_authorized_ && !verify && can_batch(item)) {
            const auto parent = Parent(entry.destination);
            const auto path_order = [](std::wstring_view a, std::wstring_view b) {
                return CompareStringOrdinal(a.data(), static_cast<int>(a.size()),
                    b.data(), static_cast<int>(b.size()), TRUE) == CSTR_LESS_THAN;
            };
            std::set<std::wstring_view, decltype(path_order)> targets(path_order);
            size_t remaining = ipc::kShellCopyBatchPathChars;
            operation.items.reserve((std::min)(work.size() - i, ipc::kShellCopyBatchItems));
            size_t end = i;
            for (; end < work.size() && end - i < ipc::kShellCopyBatchItems; ++end) {
                const auto& next = work[end];
                const auto chars = next.entry.source.size() + next.entry.destination.size();
                if (!can_batch(next) || chars > remaining || Parent(next.entry.destination) != parent ||
                    !targets.insert(next.entry.destination).second) break;
                remaining -= chars;
                operation.items.push_back({next.entry.source, next.entry.destination, next.entry.source_identity.identity, {}});
            }
            if (end > i + 1) {
                operation.kind = ipc::ShellOperationKind::CopyBatch;
                ShellCompletion result;
                if (!DispatchShellOperation(std::move(operation), result)) return;
                if (result.cancelled) transfer_cancel_.store(true);
                record_bytes(result.shell_items);
                failure = static_cast<HRESULT>(result.hr);
                failed_path = FAILED(failure) && result.failed_path.empty() ? entry.source : result.failed_path;
                const bool known = result.shell_items.size() == end - i;
                const bool cancelled_before_dispatch = result.cancelled && SUCCEEDED(failure) && result.shell_items.empty();
                for (size_t j = i; j < end; ++j) {
                    const auto& current = work[j];
                    const auto& planned = current.entry;
                    TransferItemResult row{planned.source, planned.destination};
                    const auto* output = known ? &result.shell_items[j - i] : nullptr;
                    const bool confirmed = output && output->source == planned.source;
                    if (confirmed && SUCCEEDED(output->hr) && !output->skipped) {
                        record_completion(current, *output, {}, row);
                    } else if (cancelled_before_dispatch || (confirmed && (output->hr == E_PENDING ||
                        retryable_failure(current, output->hr, result.cancelled)))) {
                        unstarted.push_back(planned);
                    }
                    if (row.state == TransferItemState::Incomplete && SUCCEEDED(failure) && !cancelled())
                        fail(ERROR_GEN_FAILURE, planned.source);
                    outcome.items.push_back(std::move(row));
                }
                i = end - 1;
                continue;
            }
            operation.items.clear();
        }
        ipc::ShellOperationItem source{entry.source, entry.destination, entry.source_identity.identity, {}};
        if (item.choice == ConflictChoice::Replace) {
            // An editor can change the existing file in place while the conflict
            // window is open, without changing its file ID.
            WIN32_FILE_ATTRIBUTE_DATA current{};
            FILE_BASIC_INFO basic{};
            if ((item.target_change && (!GetFileInformationByHandleEx(item.target_identity.Get(),
                    FileBasicInfo, &basic, sizeof(basic)) || basic.ChangeTime.QuadPart != *item.target_change)) ||
                !Metadata(entry.destination, current) || current.dwFileAttributes != item.target.dwFileAttributes ||
                Bytes(current) != Bytes(item.target) || CompareFileTime(&current.ftLastWriteTime, &item.target.ftLastWriteTime)) {
                fail(ERROR_FILE_INVALID, entry.destination);
                outcome.items.push_back(std::move(state));
                continue;
            }
            source.expected_destination_identity = item.target_identity.identity;
            // Even SHARE_DELETE keeps a removed target pending until close, blocking Shell replacement.
            // Keep the confirmed ID for the Shell callback, but release our target handle before mutation.
            item.target_identity.handle.reset();
        }
        if (req.is_undo && !source.expected_identity.Valid()) {
            fail(ERROR_FILE_INVALID, entry.source); outcome.items.push_back(state); continue;
        }
        operation.items.push_back(source);
        ShellCompletion result;
        if (!DispatchShellOperation(std::move(operation), result)) return;
        if (result.cancelled) transfer_cancel_.store(true);
        record_bytes(result.shell_items);
        const auto root = std::find_if(result.shell_items.begin(), result.shell_items.end(), [&](const auto& value) {
            return SamePath(value.source, entry.source);
        });
        if (root != result.shell_items.end() && SUCCEEDED(root->hr) && !root->skipped &&
            (!entry.directory || (SUCCEEDED(static_cast<HRESULT>(result.hr)) && !result.cancelled))) {
            record_completion(item, *root, source.expected_identity, state);
        } else if (root != result.shell_items.end() && root->skipped && SUCCEEDED(root->hr)) {
            state.state = TransferItemState::Skipped; ++processed;
        }
        if (FAILED(static_cast<HRESULT>(result.hr))) {
            failure = static_cast<HRESULT>(result.hr);
            failed_path = result.failed_path.empty() ? entry.source : result.failed_path;
            const bool no_outputs = std::none_of(result.shell_items.begin(), result.shell_items.end(), [](const auto& value) {
                return SUCCEEDED(value.hr) && !value.skipped;
            });
            if (no_outputs && failure == HRESULT_FROM_WIN32(ERROR_NOT_SAME_DEVICE) &&
                req.type == OpType::Move && !req.is_undo && !shell_elevation_authorized_ && !cancelled() &&
                entry.source_identity.Get() && MoveDestinationDenied(entry)) {
                failure = COPYENGINE_E_ACCESS_DENIED_DEST;
                failed_path = entry.destination;
            }
            if (no_outputs && retryable_failure(item, failure, result.cancelled)) unstarted.push_back(entry);
        } else if (state.state == TransferItemState::Incomplete && !cancelled()) fail(ERROR_GEN_FAILURE, entry.source);
        if (verify && !cancelled() && SUCCEEDED(failure)) {
            SetStatus([](OpStatus& status) { status.phase = OpPhase::Verifying; });
            for (const auto& output : result.shell_items) {
                if (cancelled()) break;
                if (FAILED(output.hr) || output.skipped) continue;
                const auto verified = VerifyCopiedFile(output.source, output.destination,
                    transfer_cancel_, transfer_pause_, verification_buffer, failed_path);
                if (FAILED(verified)) { failure = verified; break; }
            }
        }
        // A failed subtree never authorizes undo or replay of the entire root.
        if (state.state == TransferItemState::Incomplete) {
            for (const auto& child : result.shell_items) {
                if (SamePath(child.source, entry.source) || FAILED(child.hr) || child.skipped || child.destination.empty()) continue;
                const auto attrs = GetFileAttributesW(child.destination.c_str());
                if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY)) continue;
                outcome.items.push_back({child.source, child.destination, false, false,
                    TransferItemState::Completed, true, req.type == OpType::Move});
                completed.sources.push_back(child.source); destinations.push_back(child.destination);
                remember_product(child.destination, item.preexisting);
            }
        }
        outcome.items.push_back(std::move(state));
    }
    CompletedOperation removed_directories;
    removed_directories.type = OpType::Move;
    removed_directories.task_id = task_id;
    removed_directories.cut_clipboard_sequence = req.cut_clipboard_sequence;
    // Merged containers are recorded separately from undo, which may only move their new contents.
    if (req.type == OpType::Move && SUCCEEDED(failure) && !cancelled()) {
        for (auto it = merged_directories.rbegin(); it != merged_directories.rend(); ++it) {
            wait_if_paused();
            if (FAILED(failure) || cancelled()) break;
            const auto& entry = it->entry;
            if (!entry.source_identity.Get()) continue;
            // A conflict prompt or transfer can outlive the original destination.
            const auto current = FileObjectReference::Open(entry.destination);
            if (!it->target_identity.Matches(current.Get())) {
                fail(ERROR_FILE_INVALID, entry.destination);
                break;
            }
            if (cancelled()) break;
            DWORD error = ERROR_SUCCESS;
            if (!entry.source_identity.Delete(entry.source, error)) {
                if (req.is_undo || (error != ERROR_DIR_NOT_EMPTY && error != ERROR_PATH_NOT_FOUND && error != ERROR_FILE_NOT_FOUND))
                    fail(error, entry.source);
            } else if (req.is_undo) {
                completed.sources.push_back(entry.source); destinations.push_back(entry.destination);
                completed.undo_produced_identities.push_back(entry.source_identity.identity);
                identities.push_back({}); references.push_back({});
            } else {
                removed_directories.sources.push_back(entry.source);
                removed_directories.destinations.push_back(entry.destination);
            }
        }
    }
    if (!completed.sources.empty()) PushUndo(completed, &destinations, &identities, &references, task_id, std::move(versions));
    if (!removed_directories.sources.empty()) {
        std::lock_guard lock(mutex_);
        completions_.push_back(std::move(removed_directories));
    }
    for (const auto& item : outcome.items)
        if (item.state == TransferItemState::Incomplete) outcome.remaining_sources.push_back(item.source);
    outcome.can_resume = !req.is_undo && !unstarted.empty();
    LockReport locks;
    if (!req.is_undo && FAILED(failure) && !cancelled() && !unstarted.empty()) {
        QueueItem retry;
        retry.req = req; retry.seq = task_id; retry.retry_transfer_plan = unstarted;
        locks = CaptureLockedFailure(retry, failure, failed_path, cancelled);
        if (locks.owners.empty() && !IsLockFailure(failure)) {
            retry.req.sources.clear();
            for (const auto& entry : unstarted) retry.req.sources.push_back(entry.source);
            CaptureElevationFailure(std::move(retry), failure, failed_path);
        }
    }
    SetStatus([&](OpStatus& status) {
        status.active = false; ++status.completed_ops; status.completed_items = processed; status.total_items = work.size();
        status.phase = cancelled() ? OpPhase::Cancelled : FAILED(failure) ? OpPhase::Failed : OpPhase::Completed;
        status.failure_hr = cancelled() ? S_OK : failure; status.failed_path = failed_path;
        status.transferred_bytes = completed_bytes;
        status.locked_path = locks.path; status.lock_owners = locks.owners;
        status.lock_retry_available = lock_retry_.has_value();
        status.last_error = FAILED(failure) && !cancelled() ? format::FileOperationErrorText(failure) + L" | " + failed_path : L"";
        status.summary = cancelled() ? l10n::Get(l10n::StringId::OperationCancelled)
            : FAILED(failure) ? status.last_error : l10n::Get(l10n::StringId::OpCompleted);
        if (!cancelled() && SUCCEEDED(failure)) status.percent = 100.0f;
        outcome.phase = status.phase; outcome.failure_hr = status.failure_hr;
        // Earlier attempts can still hold the old source open after a successful
        // cross-volume move. Retire only the moved paths from those retry plans.
        if (req.type == OpType::Move && !completed.sources.empty() &&
            (!incomplete_transfers_.empty() || !copy_failures_.empty())) {
            const std::unordered_set<std::wstring_view> moved(completed.sources.begin(), completed.sources.end());
            const auto was_moved = [&](const TransferPlanEntry& entry) { return moved.contains(entry.source); };
            // The parallel copy worker also saves a prompt with its own copy
            // of the plan. Its lock/elevation decision cannot be reassigned
            // to another source. Unmoved items remain resumable below.
            std::erase_if(copy_failures_, [&](const CopyFailure& copy) {
                const auto& saved = copy.retry.retry_transfer_plan;
                return std::any_of(saved.begin(), saved.end(), was_moved);
            });
            for (auto& pending : incomplete_transfers_) {
                auto& remaining = pending.retry_transfer_plan;
                const auto removed = std::erase_if(remaining, was_moved);
                if (removed && !remaining.empty()) {
                    pending.req.sources.clear();
                    for (const auto& entry : remaining) pending.req.sources.push_back(entry.source);
                }
            }
            std::erase_if(incomplete_transfers_, [](const QueueItem& pending) {
                return pending.retry_transfer_plan.empty();
            });
        }
        if (outcome.can_resume) {
            QueueItem continuation;
            continuation.req = req; continuation.seq = task_id;
            continuation.retry_transfer_plan = std::move(unstarted);
            incomplete_transfers_.push_back(std::move(continuation));
            if (incomplete_transfers_.size() > 16) incomplete_transfers_.pop_front();
        }
        transfer_outcomes_.push_back(std::move(outcome));
    });
}
}

// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

// ops_manager.h — Operation queue, progress status, undo stack (UI-process side).
//
// Ordinary copies prefer the transfer worker. The owner can run independent
// short operations or a disjoint-volume file copy alongside a transfer.
// Copy/move/rename
// execute through Shell APIs in Pulse.Shell.exe (ShellClient). Context menus have a separate
// client worker. Submit/Cancel/Undo/Status never run blocking operations on the UI.
//
// Undo model (stage 1B-1):
//   Move          -> undo = move the copies at dest back to their original parent
//   Rename        -> undo = rename back to the original name
//   Copy          -> undo = recycle-delete the produced copies (Explorer-like)
//   CreateFolder /
//   CreateTextFile-> undo = recycle-delete the created item
//   RecycleDelete -> undo = restore the original paths from $Recycle.Bin
//   RealDelete    -> never recorded, not undoable.
#pragma once
#include "clipboard_content.h"
#include "delete_service.h"
#include "destination_guard.h"
#include "file_lock_owner.h"
#include "name_input.h"
#include "operation_conflict.h"
#include "operation_status.h"
#include "recycle_undo_validation.h"
#include "file_object_reference.h"
#include "delete_item_progress.h"
#include "transfer_rate.h"
#include "../common/shell_menu_item.h"
#include "../ipc/shell_client.h"
#include "../ipc/file_operation_protocol.h"
#include <windows.h>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <atomic>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace pulse::ops {

struct DriveLabelBackend;
struct DuplicateBatch;

struct DeleteIntegrationProbe;
struct OperationJournalProbe;

enum class FolderAction { None, GroupSelection, DissolveFolders, RestoreEmptyFolder, RemoveCreatedFolder };
enum class CollisionPolicy { System, Replace, KeepBoth };
struct DeleteRequestTarget {
    std::wstring path;
    std::vector<std::wstring> physical_paths;
    bool recycle_item = false; // resolve an existing $I companion on the worker
};

struct OpRequest {
    OpType type = OpType::Copy;
    FolderAction folder_action = FolderAction::None;
    uint64_t undo_group = 0;
    std::wstring undo_label;
    std::optional<FILE_BASIC_INFO> folder_metadata;
    std::vector<std::wstring> sources;
    std::wstring dest_dir;    // Copy / Move
    uint32_t cut_clipboard_sequence = 0; // Attribute confirmed moves to their clipboard snapshot.
    std::wstring new_name;    // Rename
    std::vector<std::wstring> new_names; // BatchRename names / undo Move full original paths
    CollisionPolicy collision_policy = CollisionPolicy::System; // Copy / Move
    bool is_undo = false;     // undo-originated ops do not re-enter the stack
    uint64_t undo_revision = 0; // reservation for inverses; never serialized
    DeleteOrigin delete_origin = DeleteOrigin::Selection;
    std::shared_ptr<const DuplicateBatch> duplicate_batch;
    // Logical rows may own more than one physical root (Recycle Bin $R/$I).
    // These describe targets, never authorization or a recyclability claim.
    std::vector<DeleteRequestTarget> delete_targets;
    // Session only, aligned with sources. Empty identities require review after queueing.
    std::vector<FileIdentity> delete_identities;
    std::vector<std::wstring> recycle_paths; // exact selected recycle payloads; also used by Undo
    std::vector<RecycleUndoIdentity> recycle_undo_identities; // in-session worker proof, never persisted
    std::vector<FileIdentity> undo_produced_identities; // historical identities aligned with inverse sources
    std::vector<ProducedVersion> undo_versions; // copy/create inverse only
    std::vector<std::wstring> undo_cleanup_directories; // pending empty-directory cleanup; never rescan descendants
    ClipboardContent clipboard_content; // PasteAsFile, session only
    std::shared_ptr<const NameInput> name_input; // Explicit user input only, never journaled.
    // Single-item move with a link at the original path. Never replay as a plain move.
    std::function<void(HRESULT, std::wstring)> link_migration_completed;
};

struct NameConflict {
    uint64_t task_id = 0;
    OpRequest request;
};

// Session-only snapshot of an untouched Shell request; never journaled.
struct TransferPlanEntry {
    std::wstring source;
    std::wstring destination;
    bool directory = false;
    bool reparse = false;
    uint64_t bytes = 0;
    FILETIME modified{};
    FileObjectReference source_identity;
};

struct UndoEntry {
    OpType type = OpType::Copy;
    uint64_t undo_group = 0;
    std::wstring undo_label;
    std::optional<FILE_BASIC_INFO> folder_metadata;
    std::vector<std::wstring> sources;
    std::vector<std::wstring> destinations; // actual names, including keep-both results
    std::wstring dest_dir;
    std::wstring new_name;
    bool supported = true;    // false = recorded for history, cannot be undone
    bool recycle_verified = false; // worker-only cache; never trusted from persisted JSON
    std::vector<RecycleUndoIdentity> recycle_identities;
    std::vector<FileIdentity> produced_identities;
    std::vector<ProducedVersion> produced_versions;
    std::vector<FileObjectReference> produced_references; // retain virtual filesystem IDs for this session
    bool session_only = false;
    std::vector<std::wstring> cleanup_directories; // known content already restored; only delete these empty directories
};

struct DeleteOutcome {
    uint64_t task_id = 0;
    bool mutated = false; // at least one confirmed logical target, not proof of zero side effects
    bool uncertain = false; // attempted plan with incomplete/lost backend evidence
};

struct CompletedOperation {
    OpType type = OpType::Copy;
    uint64_t task_id = 0;
    uint32_t cut_clipboard_sequence = 0;
    std::vector<std::wstring> sources;
    std::vector<std::wstring> destinations;
    std::optional<std::wstring> volume_label;
};

enum class TransferItemState { Completed, Skipped, Incomplete };

struct TransferItemResult {
    std::wstring source;
    std::wstring destination;
    bool directory = false;
    bool reparse = false;
    TransferItemState state = TransferItemState::Incomplete;
    bool destination_committed = false; // confirmed output survived this task's rollback
    bool source_removed = false; // identity-checked move cleanup or whole-directory rename
};

struct TransferOutcome {
    uint64_t task_id = 0;
    OpType type = OpType::Copy;
    OpPhase phase = OpPhase::Failed;
    HRESULT failure_hr = S_OK;
    bool plan_complete = false;
    bool can_resume = false; // frozen remaining plan is available through ResumeIncompleteTransfer
    std::vector<TransferItemResult> items;
    // Exact planned leaves and empty directories only; never a partially completed subtree root.
    std::vector<std::wstring> remaining_sources;
};

struct RecoveryEntry {
    uint64_t sequence = 0;
    OpRequest request;
    bool was_active = false;
    bool outcome_unknown = false; // no terminal evidence; retain for inspection without replay
};

struct RecoverySnapshot {
    std::vector<RecoveryEntry> entries;
    bool has_uncertain_destructive = false;
    size_t retryable_count = 0;
};

using ShellMenuItem = pulse::ShellMenuItem;

class OpsManager {
public:
    explicit OpsManager(bool record_undo = true);
    ~OpsManager();

    // notify is invoked from worker/IPC threads whenever status changes.
    void Start(std::function<void()> notify);
    void Stop();
    bool HasPendingFileOperations() const;
    void BeginShutdown();

    void SetJournalPath(std::wstring path);
    // First-window recovery owner only: load/retain entries from several
    // per-window journals while routing new work to the first (legacy) path.
    void SetJournalPaths(std::vector<std::wstring> paths);
    RecoverySnapshot PendingRecovery() const;
    bool RetryRecovery();
    void DiscardRecovery();
    void SetVerifyCopies(bool enabled) noexcept { verify_copies_.store(enabled); }
    // Owner window for the shell dialogs the open thread raises (打开方式…,
    // 属性). Explorer parents those to the folder window; passing our own HWND
    // keeps them tied to Pulse instead of whatever happens to be foreground
    // when the ops thread gets to the request.
    void SetUiWindow(HWND hwnd) noexcept;
    HWND UiWindow() const noexcept { return ui_hwnd_.load(); }

    uint64_t Submit(OpRequest req, bool* delete_conflict = nullptr);
    void CancelCurrent();
    void PauseCurrent();
    void ResumeCurrent();
    // ID-checked controls apply only to the active in-process copy/move task.
    bool CancelTask(uint64_t task_id);
    bool PauseTask(uint64_t task_id);
    bool ResumeTask(uint64_t task_id);
    std::optional<ConflictItemInfo> PendingConflict() const;
    void ResolveConflict(uint64_t token, ConflictChoice choice, bool apply_to_all, std::wstring name = {});
    std::optional<NameConflict> TakeNameConflict();
    bool ResolveConflicts(uint64_t token, const std::vector<ConflictResolution>& rows);
    std::vector<TransferOutcome> DrainTransferOutcomes();
    bool CanResumeTransfer(uint64_t task_id) const;
    uint64_t ResumeIncompleteTransfer(uint64_t task_id);
    OpStatus PendingRetry() const;
    bool IsLockedFailureCurrent(uint64_t task_id) const;
    bool RetryLockedOperation(uint64_t task_id, bool end_owners);
    void CancelLockedRetry(uint64_t task_id);
    bool IsElevationFailureCurrent(uint64_t task_id) const;
    bool RetryElevatedOperation(uint64_t task_id);
    void CancelElevationRetry(uint64_t task_id);
    std::optional<DeleteConfirmation> PendingDeleteConfirmation() const;
    void ResolveDeleteConfirmation(uint64_t token, bool accepted);
    std::vector<DeleteOutcome> DrainDeleteOutcomes();

    // Queued Shell launch; execution lives in an isolated Pulse.Shell session.
    void OpenWith(const std::wstring& path,
                  std::function<ImageOpenContext()> image_context = {});
    void RevealInExplorer(const std::wstring& path);
    std::vector<std::wstring> DrainShellLaunchErrors();

    // Shell properties in an isolated session with its own window lifetime.
    void ShowProperties(const std::wstring& path);
    // Several items: one merged Explorer sheet (SHMultiFileProperties) on a
    // session process that pumps messages while the sheet is open.
    void ShowProperties(const std::vector<std::wstring>& paths);

    // Any registry shell verb ("print", "edit", …) in the Shell session.
    void ExecuteVerb(const std::wstring& path, const std::wstring& verb);

    // Open `file` with a specific application (open-with MRU entry).
    void OpenWithApp(const std::wstring& app_exe, const std::wstring& file);

    void LaunchProgram(const std::wstring& path, const std::wstring& directory);

    // Expand a registry command template (%1/%L) and launch it on the open thread.
    void ExecuteCommand(const std::wstring& command, const std::wstring& path);

    // `wt.exe -d <dir>` in the Shell session.
    void OpenTerminal(const std::wstring& dir);

    // --- Explorer context-menu sessions (pulse_shell IContextMenu) ---------
    // Runs on a dedicated forwarding thread so a slow pipe reconnect or an
    // in-flight transfer never delays a right-click. The callback fires on the
    // shell client's reader thread; PostMessage from it, do not paint.
    using ShellMenuCallback =
        std::function<void(uint32_t token, std::vector<ShellMenuItem> items, bool partial,
                           std::vector<std::wstring> slow_clsids)>;
    void SetShellMenuCallback(ShellMenuCallback cb);
    // Returns a token identifying the session (0 when the manager is stopped).
    uint32_t QueryShellMenu(std::vector<std::wstring> paths, void* owner_hwnd,
                            bool background, bool extended,
                            std::vector<std::wstring> disabled_clsids = {});
    void InvokeShellMenu(uint32_t token, uint32_t item_id,
                         std::wstring verb = {}, std::wstring text = {}); // host auto-closes after
    void CloseShellMenu(uint32_t token);                    // dismissed without invoke
    struct ShellMenuCompletions {
        bool finished = false;
        std::wstring errors;
        std::wstring created_path;
    };
    ShellMenuCompletions TakeCtxInvokeDone();

    bool CanUndo() const;
    std::wstring UndoLabel() const;   // "撤销移动 xxx" etc; empty if none
    uint64_t Undo();

    OpStatus Status(uint64_t preferred_task_id = 0) const;
    // Session-only task snapshots; reading and clearing never touch the filesystem.
    struct TaskActivity {
        int count = 0;
        bool failed = false;
    };
    TaskActivity GetTaskActivity() const { return CollectTasks(nullptr); }
    std::vector<OpStatus> TaskStatuses() const;
    void ClearFinishedTasks();
    std::vector<CompletedOperation> DrainCompletions();

    // Undo serialization for explicit imports and tests; window preferences never persist it.
    std::wstring UndoToJson() const;
    bool UndoFromJson(const std::wstring& in);

private:
    friend struct DeleteIntegrationProbe;
    friend struct TransferIntegrationProbe;
    friend struct ShellCompletionTestProbe;
    friend struct TerminalMenuTestProbe;
    friend struct UndoIdentityTestProbe;
    friend struct MutationUndoTestProbe;
    friend struct NetworkUndoTestProbe;
    friend struct OperationJournalProbe;
    friend struct OperationRecordsTestProbe;
    struct QueueItem {
        OpRequest req;
        std::wstring open_path;   // non-empty => ShellExecuteEx instead
        std::wstring open_verb;   // "open" (default) / "properties" / ...
        std::wstring open_args;   // e.g. -d "<dir>" for wt.exe
        std::wstring open_file;   // explicit program (empty => open_path is the file)
        std::vector<std::wstring> open_paths; // multi-item "properties"
        std::function<ImageOpenContext()> image_context;
        uint64_t seq = 0;
        ULONGLONG enqueued_at = 0; // diagnostics: queue wait vs shell cost
        unsigned bypasses = 0;
        bool queued_delete = false;
        uint64_t recovery_sequence = 0; // retained until deletion is admitted
        bool lock_retry = false;
        bool elevated_retry = false;
        uint64_t retry_generation = 0;
        HRESULT retry_failure_hr = S_OK;
        std::wstring retry_failed_path;
        bool retry_rename_identity = false;
        FileIdentity rename_source_id;
        std::vector<LockOwner> close_first; // deliberately absent from persisted OpRequest
        std::vector<TransferPlanEntry> retry_transfer_plan;
        std::vector<FileObjectReference> retry_source_references;
    };

    struct MenuJob {
        enum class Kind { Query, Invoke, Close } kind = Kind::Query;
        uint32_t token = 0;
        uint32_t item_id = 0;
        uint32_t owner_hwnd = 0;
        bool background = false;
        bool extended = false;
        std::vector<std::wstring> paths;
        std::vector<std::wstring> disabled_clsids;
        std::wstring verb;
        std::wstring text;
    };

    void WorkerThread();
    void StartShellClient();
    ipc::ShellClient::Owner ShellOwner() const;
    void MenuThread();
    ipc::ShellClient& OperationClient() const;
    std::shared_ptr<OpsManager> ParallelCopy(uint64_t task_id = 0) const;
    void SchedulerThread();
    static bool Schedulable(const QueueItem& item);
    static bool SingleSelectionDelete(const OpRequest& req);
    size_t SelectTask(std::unique_lock<std::mutex>& lock, bool parallel);
    void CompleteParallelCopy(OpsManager& copy);
    void CreateDuringCopy(QueueItem item);
    struct OpenMailbox {
        // Launch callbacks own only this mailbox; the forwarding worker may
        // outlive OpsManager after the bounded shutdown wait.
        ipc::ShellClient::Owner shell_owner;
        std::mutex mutex;
        std::condition_variable cv;
        std::condition_variable finished_cv;
        std::deque<QueueItem> queue;
        std::deque<std::wstring> errors;
        std::atomic<HWND> owner{nullptr};
        bool running = true;
        bool finished = false;
        std::function<void()> before_execute; // isolated regression gate, empty in production
    };
    static void StartOpenShellClient(const std::shared_ptr<OpenMailbox>& mailbox,
                                     std::function<void()> notify);
    void ReleaseShellClients(const std::shared_ptr<OpenMailbox>& mailbox);
    static void OpenThread(std::shared_ptr<OpenMailbox> mailbox);
    // front = interactive dialog request (打开方式…, 属性): it jumps ahead of
    // queued opens so the dialog answers the click. Plain opens keep FIFO order.
    void EnqueueOpen(QueueItem item, bool front = false);
    void RunShellOp(const OpRequest& req, uint64_t task_id, const FileIdentity* rename_identity = nullptr,
                    bool lock_retry = false, const std::vector<FileIdentity>* continuation_identities = nullptr,
                    DestinationGuard* continuation_guard = nullptr);
    void RunManualRecycleRestore(const OpRequest& req,
        decltype(&IsCurrentUserRecyclePayload) owns_payload = &IsCurrentUserRecyclePayload,
        DestinationGuard* continuation_guard = nullptr);
    void RunDriveLabelRename(const OpRequest& req, uint64_t task_id,
                            decltype(&SetVolumeLabelW) set_label = &SetVolumeLabelW,
                            const DriveLabelBackend* backend = nullptr);
    void RunDelete(const QueueItem& item,
                   const std::vector<std::wstring>& prior_deleted = {},
                   const std::vector<std::wstring>& prior_recycled = {},
                   const std::vector<std::wstring>& prior_recycle_destinations = {});
    void FinishDelete(const QueueItem& item, std::wstring error,
                      const std::vector<std::wstring>& deleted_paths = {}, bool executed = false,
                      bool uncertain = false, const std::vector<std::wstring>& recycled_paths = {},
                      const std::vector<std::wstring>& recycle_destinations = {}, bool cancelled = false,
                      const LockReport& locks = {}, HRESULT failure_hr = S_OK,
                      const std::wstring& failed_path = {});
    DeleteService delete_service_;
    std::mutex delete_wait_mutex_;
    std::condition_variable delete_wait_cv_;
    std::atomic<bool> delete_active_{false};
    DeleteItemProgress delete_item_progress_; // guarded by mutex_, like status_
    std::atomic<bool> delete_cancel_{false};
    struct ShellCompletion {
        uint32_t hr = 0;
        bool cancelled = false;
        std::wstring error;
        std::wstring failed_path;
        std::vector<std::wstring> deleted_paths;
        std::vector<std::wstring> recycled_paths;
        std::vector<std::wstring> recycle_destinations;
        std::vector<FileIdentity> produced_identities;
        std::vector<ipc::ShellOperationItemResult> shell_items;
        std::wstring menu_created_path;
    };
    void OnShellDone(uint32_t id, ShellCompletion result);
    bool WaitShellDone(uint32_t id, ShellCompletion& result);
    bool DispatchShellOperation(ipc::ShellOperationRequest request, ShellCompletion& result);
    ConflictChoice WaitForRenameConflict(ConflictItemInfo info, std::wstring& name);
    void CaptureNameConflictLocked(const OpRequest& req, uint64_t task_id, const NameRetryAnchor& anchor);
    void RunPasteAsFile(const OpRequest& req, uint64_t task_id);
    void RunBasicShellOperation(const OpRequest& req, uint64_t task_id,
        const FileIdentity* rename_identity = nullptr,
        const std::vector<FileIdentity>* continuation_identities = nullptr);
    void RunTransfer(const OpRequest& req, uint64_t task_id,
                     const std::vector<TransferPlanEntry>& prior_plan = {});
    void RunLinkMigration(const OpRequest& req);
    void ExecuteFileOperation(QueueItem& item);
    void RunElevatedDriveLabel(const QueueItem& item);
    void RunFolderAction(const OpRequest& req, uint64_t task_id);
    void ContinueFolderUndo(const OpRequest& req);
    bool RefreshProducedUndoReferences(OpRequest& request);
    LockReport CaptureLockedFailure(const QueueItem& retry, HRESULT error,
                                   const std::wstring& failed_item, const LockCancelled& cancelled);
    static QueueItem RemainingDeleteRetry(const QueueItem& admitted, const DeletePlan& accepted,
                                         const std::vector<std::wstring>& actual);
    bool PrepareLockRetry(QueueItem& item);
    bool CaptureElevationFailure(QueueItem retry, HRESULT error, const std::wstring& failed_item);
    TaskActivity CollectTasks(std::vector<OpStatus>* tasks) const;
    void SetStatus(const std::function<void(OpStatus&)>& fn);
    bool MatchesActiveTransferLocked(uint64_t task_id) const;
    void RememberFinishedTaskLocked(bool allow_new);
    void RefreshElevationStatusLocked();
    void SaveCopyRetryLocked(OpsManager& worker);
    struct RetryView {
        const OpStatus* status = nullptr;
        const QueueItem* item = nullptr;
    };
    RetryView FindRetryLocked(uint64_t task_id, bool elevated) const;
    void RetireRetryLocked(uint64_t task_id);
    void RefreshRecycleUndoValidity();
    void InvalidateRecycleUndo(const std::vector<std::wstring>& changed, bool uncertain = false);
    void PushUndo(const OpRequest& req,
                  const std::vector<std::wstring>* actual_destinations = nullptr,
                  const std::vector<FileIdentity>* produced_identities = nullptr,
                  const std::vector<FileObjectReference>* produced_references = nullptr,
                  uint64_t task_id = 0, std::vector<ProducedVersion> versions = {});
    void FinishMutationUndo(const OpRequest& req);
    void FinishRecycleUndo(const OpRequest& req);
    bool FinishMutationUndoLocked(const OpRequest& req); // caller holds mutex_
    bool FinishRecycleUndoLocked(const OpRequest& req); // caller holds mutex_
    void LoadRecoveryJournal();
    bool RecordOperationStart(const QueueItem& item);
    // Returns the journal path if a stale queued record would permit replay.
    std::wstring PersistJournal(const QueueItem* starting = nullptr);
    // Empty when this journal has no serializable recovery records.
    std::wstring JournalJsonLocked(const std::wstring& path, std::set<uint64_t>* queued = nullptr) const;
    void RegisterShellMenuQuery(uint32_t token, uint32_t request_id);
    void RegisterShellMenuInvoke(uint32_t request_id, std::wstring action);
    void FinishShellMenuInvoke(std::wstring_view action, const ShellCompletion& result);
    void OnCtxItems(uint32_t client_id, std::vector<ShellMenuItem> items, bool partial,
                    std::vector<std::wstring> slow_clsids);

    std::function<void()> notify_;
    const bool record_undo_;

    mutable std::atomic<bool> undo_validation_requested_{false};
    uint64_t pending_recycle_undo_revision_ = 0; // mutex_; prevents duplicate validation requests
    mutable std::mutex mutex_;            // guards queue_ + status_ + undo_
    std::condition_variable cv_;
    std::deque<QueueItem> queue_;
    std::condition_variable scheduler_cv_;
    std::thread scheduler_thread_;
    uint64_t schedule_revision_ = 0;
    std::optional<QueueItem> parallel_item_;
    bool copy_handoff_ = false;
    std::wstring deleting_path_; // includes preparation before journal admission
    std::shared_ptr<OpsManager> parallel_copy_; // worker state only, never starts its own queue
    OpsManager* scheduler_owner_ = nullptr; // stable until the owner joins scheduler_thread_
    std::mutex journal_write_mutex_;
    bool journal_flush_requested_ = false; // mutex_; Stop also checkpoints after worker shutdown
    std::optional<QueueItem> active_item_;
    std::optional<QueueItem> lock_retry_;
    std::optional<QueueItem> elevation_retry_;
    struct CopyFailure {
        OpStatus status;
        QueueItem retry;
    };
    std::deque<CopyFailure> copy_failures_;
    bool primary_copy_shared_ = false;
    std::optional<NameConflict> name_conflict_;
    bool shell_elevation_authorized_ = false; // operation worker only; scoped to a consented retry
    std::atomic<bool> lock_retry_active_{false};
    std::atomic<bool> lock_retry_cancel_{false};
    std::atomic<uint64_t> lock_retry_generation_{1};
    std::vector<RecoveryEntry> pending_recovery_;
    struct JournalState;
    // Shell operation workers do not configure application recovery journals.
    std::unique_ptr<JournalState> journal_;
    OpStatus status_;
    std::optional<OpStatus> dequeued_task_status_; // covers dequeue before first status publication
    std::deque<OpStatus> finished_tasks_; // mutex_; bounded terminal snapshots, oldest first
    std::deque<UndoEntry> undo_;
    uint64_t undo_revision_ = 1;
    std::deque<CompletedOperation> completions_;
    std::deque<DeleteOutcome> delete_outcomes_;
    std::deque<TransferOutcome> transfer_outcomes_; // mutex_; drained by the owning UI
    std::deque<QueueItem> incomplete_transfers_; // mutex_; at most 16 frozen recovery plans
    std::set<uint64_t> scheduled_recovery_;

    std::thread thread_;
    bool running_ = false;
    bool accepting_ = true; // mutex_; shutdown rejects submissions until Start
    bool file_operation_in_flight_ = false; // covers dequeue before status publication
    uint64_t pending_mutation_undo_revision_ = 0; // mutex_; one queued or executing mutation inverse
    std::atomic<bool> stopping_{false};
    uint64_t next_seq_ = 1;

    std::atomic<uint32_t> current_req_id_{0};
    std::atomic<bool> shell_cancel_requested_{false};
    std::atomic<ULONGLONG> shell_activity_tick_{0};
    std::atomic<bool> transfer_active_{false};
    std::atomic<bool> transfer_cancel_{false};
    std::atomic<bool> transfer_pause_{false};
    std::atomic<bool> verify_copies_{false};
    std::atomic<uint64_t> shell_progress_base_{0};
    std::atomic<uint64_t> shell_progress_total_{0};
    std::atomic<uint64_t> shell_bytes_base_{0};
    TransferRateEstimator shell_transfer_rate_; // mutex_
    mutable std::mutex transfer_control_mutex_;
    std::condition_variable transfer_control_cv_;
    std::optional<ConflictItemInfo> pending_conflict_;
    uint64_t next_conflict_token_ = 1;
    uint64_t resolved_conflict_token_ = 0;
    ConflictChoice resolved_conflict_choice_ = ConflictChoice::Cancel;
    std::wstring resolved_conflict_name_;
    bool resolved_conflict_apply_all_ = false;
    std::vector<ConflictResolution> resolved_conflict_rows_;

    // Each request owns its terminal result, including deletion evidence.
    std::mutex done_mutex_;
    std::condition_variable done_cv_;
    std::map<uint32_t, ShellCompletion> done_results_;

    // Menu/file-operation callbacks may capture this. Acquire before workers
    // start; release after both workers join, waiting for in-flight callbacks.
    // Opening has a separate owner in OpenMailbox and cannot extend this one.
    ipc::ShellClient::Owner shell_owner_;

    // Context-menu forwarding thread + token <-> pipe-request-id bookkeeping.
    std::thread menu_thread_;
    bool menu_running_ = false;
    mutable std::mutex menu_mutex_;
    std::condition_variable menu_cv_;
    std::deque<MenuJob> menu_queue_;
    ShellMenuCallback menu_cb_;
    uint32_t next_menu_token_ = 1;
    std::map<uint32_t, uint32_t> menu_session_by_token_;  // token -> query req id
    std::map<uint32_t, uint32_t> menu_token_by_session_;  // query req id -> token
    std::map<uint32_t, std::wstring> ctx_invoke_actions_; // invoke req id -> action
    ShellMenuCompletions ctx_invoke_done_;

    // Dedicated IPC forwarding thread; Shell code runs outside this process.
    std::thread open_thread_;
    // Owner for the shell dialogs above; written by the UI thread only.
    std::atomic<HWND> ui_hwnd_{nullptr};
    std::shared_ptr<OpenMailbox> open_mailbox_;
    mutable std::mutex open_mutex_;
};

// wt.exe argument string for "open terminal here" (unit-tested; launching is
// compile-verified only in 1B-2).
std::wstring TerminalCommandLine(const std::wstring& dir);

} // namespace pulse::ops

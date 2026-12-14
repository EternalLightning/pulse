// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once

#include "file_lock_owner.h"
#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>

namespace pulse::ops {

enum class OpType { Copy, Move, RecycleDelete, RealDelete, Rename, CreateFolder, CreateTextFile, RestoreRecycle, EmptyRecycle, BatchRename, RemoveEmptyFolder, PasteAsFile };
inline bool IsCreateOperation(OpType type) noexcept {
    return type == OpType::CreateFolder || type == OpType::CreateTextFile || type == OpType::PasteAsFile;
}
inline bool IsDeleteOperation(OpType type) noexcept {
    return type == OpType::RecycleDelete || type == OpType::RealDelete || type == OpType::EmptyRecycle;
}
enum class OpPhase { Queued, Scanning, WaitingForConflict, Running, Paused,
                     Verifying, Cancelling, Completed, Failed, WaitingForDeleteConfirmation, Cancelled };

struct RestoreItemResult {
    std::wstring original_path;
    std::wstring recycle_path;
    std::wstring destination;
    bool restored = false;
    HRESULT error = S_OK;
};

struct OpStatus {
    bool active = false;
    OpType type = OpType::Copy;
    OpPhase phase = OpPhase::Completed;
    uint64_t task_id = 0;
    float percent = -1.0f;    // <0 = nothing to show
    std::wstring summary;     // one-line status-bar text
    std::wstring last_error;
    std::wstring source_label;
    std::wstring destination_label;
    std::wstring current_item;
    uint64_t total_bytes = 0;
    uint64_t transferred_bytes = 0;
    uint64_t total_items = 0;
    uint64_t completed_items = 0;
    double bytes_per_second = 0.0;
    double peak_bytes_per_second = 0.0;
    uint64_t eta_seconds = 0;
    uint64_t completed_ops = 0; // bumped on every finished op (UI edge detect)
    uint64_t deletes_without_mutation = 0; // suppress refusal-only model refresh
    HRESULT failure_hr = S_OK;
    std::wstring failed_path; // exact failing endpoint, independent of display text
    bool elevation_retry_available = false;
    std::wstring elevation_source_path;
    std::wstring elevation_destination_path;
    bool lock_retry_available = false; // single rename can retry without Restart Manager owners
    std::vector<RestoreItemResult> restore_results; // exact selected payload and actual per-item outcome
    std::wstring locked_path;
    std::vector<LockOwner> lock_owners;
    std::vector<std::wstring> pending_delete_paths;
};

} // namespace pulse::ops

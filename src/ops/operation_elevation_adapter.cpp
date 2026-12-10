// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "operation_elevation_adapter.h"
#include "operation_elevation_transport.h"
#include "elevated_recycle_request.h"
#include "elevated_volume_label_request.h"
#include "ops_manager.h"
#include "../common/localization.h"
#include "../common/file_operation_error.h"

#include <atomic>
#include <filesystem>
#include <set>
#include <utility>

namespace pulse::ops {
namespace {
std::vector<uint8_t> EncodeVolumeLabelRetry(const OpRequest& request) {
    if (request.type != OpType::Rename || request.sources.size() != 1 || request.is_undo) return {};
    return EncodeVolumeLabel(request.sources.front(), request.new_name);
}
std::wstring HelperPath() {
    std::wstring executable(32768, L'\0');
    const DWORD count = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (!count || count >= executable.size()) return {};
    executable.resize(count);
    return (std::filesystem::path(executable).parent_path() / L"Pulse.Shell.exe").wstring();
}
} // namespace

ipc::ShellOperationResult RecycleWithElevation(const ipc::ShellOperationRequest& request, HWND owner,
    const std::function<bool()>& cancelled, const std::function<void(size_t, size_t, const std::wstring&)>& progress) {
    struct Context {
        const ipc::ShellOperationRequest& request;
        const std::function<bool()>& cancelled;
        const std::function<void(size_t, size_t, const std::wstring&)>& progress;
        ipc::ShellOperationResult known;
        std::set<std::wstring> allowed, reported;
        std::atomic<bool> malformed{false};
        bool Read(std::span<const uint8_t> bytes, ipc::ShellOperationResult& result) const {
            ipc::PayloadReader reader(bytes.data(), bytes.size());
            if (!ipc::ReadShellOperationResult(reader, result) || reader.remaining()) return false;
            std::set<std::wstring> sources;
            for (const auto& item : result.items)
                if (!sources.insert(item.source).second || !allowed.contains(item.source)) return false;
            return true;
        }
    } context{request, cancelled, progress};
    for (const auto& item : request.items) context.allowed.insert(item.source);
    const auto payload = EncodeElevatedRecycle(request);
    if (payload.empty()) { context.known.hr = E_INVALIDARG; return context.known; }
    OperationElevationCallbacks callbacks;
    callbacks.context = &context;
    callbacks.cancelled = [](void* raw) {
        const auto& state = *static_cast<Context*>(raw);
        return state.malformed.load() || (state.cancelled && state.cancelled());
    };
    callbacks.on_progress = [](void* raw, std::span<const uint8_t> bytes) {
        auto& state = *static_cast<Context*>(raw);
        ipc::ShellOperationResult snapshot;
        if (!state.Read(bytes, snapshot) || snapshot.items.size() != 1 ||
            !state.reported.insert(snapshot.items.front().source).second) state.malformed.store(true);
        else {
            state.known.hr = snapshot.hr; state.known.cancelled = snapshot.cancelled;
            state.known.failed_path = std::move(snapshot.failed_path);
            state.known.items.push_back(std::move(snapshot.items.front()));
            if (state.progress && !state.known.items.empty())
                state.progress(state.known.items.size(), state.request.items.size(), state.known.items.back().source);
        }
        return std::vector<uint8_t>{};
    };
    const auto result = RunElevatedOperation(HelperPath(), owner, payload, callbacks);
    ipc::ShellOperationResult final;
    if (result.outcome_unknown || context.malformed.load()) context.known.hr = HRESULT_FROM_WIN32(ERROR_BROKEN_PIPE);
    else if (!result.response.empty()) {
        if (context.Read(result.response, final)) context.known = std::move(final);
        else context.known.hr = HRESULT_FROM_WIN32(ERROR_BROKEN_PIPE);
    } else { context.known.hr = result.error; context.known.cancelled = result.cancelled; }
    return context.known;
}

void OpsManager::RunElevatedDriveLabel(const QueueItem& item) {
    SetStatus([&](OpStatus& status) {
        status.active = true;
        status.task_id = item.seq;
        status.type = item.req.type;
        status.phase = OpPhase::Running;
        status.percent = -1.0f;
        status.source_label = status.current_item = item.req.sources.empty() ? L"" : item.req.sources.front();
        status.destination_label.clear();
        status.total_items = 1;
        status.completed_items = 0;
        status.total_bytes = status.transferred_bytes = 0;
        status.bytes_per_second = status.peak_bytes_per_second = 0;
        status.eta_seconds = 0;
        status.summary = l10n::Get(l10n::StringId::PermissionOperationContinue);
        status.last_error.clear();
        status.failed_path.clear();
        status.failure_hr = S_OK;
        status.lock_retry_available = false;
        status.locked_path.clear();
        status.lock_owners.clear();
    });
    const auto payload = EncodeVolumeLabelRetry(item.req);
    std::pair<OpsManager*, uint64_t> context{this, item.retry_generation};
    OperationElevationCallbacks callbacks;
    callbacks.context = &context;
    callbacks.cancelled = [](void* raw) {
        const auto& state = *static_cast<std::pair<OpsManager*, uint64_t>*>(raw);
        return state.first->stopping_.load() || state.first->shell_cancel_requested_.load() ||
            state.first->lock_retry_cancel_.load() ||
            state.second != state.first->lock_retry_generation_.load();
    };
    OperationElevationResult result;
    if (payload.empty()) result.error = E_INVALIDARG;
    else if (callbacks.cancelled(callbacks.context)) {
        result.error = HRESULT_FROM_WIN32(ERROR_CANCELLED);
        result.cancelled = true;
    } else result = RunElevatedOperation(HelperPath(), UiWindow(), payload, callbacks);
    if (!result.outcome_unknown && !result.cancelled && SUCCEEDED(result.error)) {
        const std::vector<std::wstring> destinations;
        PushUndo(item.req, &destinations);
    }
    SetStatus([&](OpStatus& status) {
        status.active = false;
        ++status.completed_ops;
        status.failure_hr = result.error;
        status.failed_path = item.req.sources.empty() ? L"" : item.req.sources.front();
        if (result.outcome_unknown) {
            status.phase = OpPhase::Failed;
            status.failure_hr = FAILED(result.error) ? result.error : E_FAIL;
            status.last_error = status.summary = l10n::Get(l10n::StringId::PermissionOperationOutcomeUnknown);
        } else if (result.cancelled || result.error == HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
            status.phase = OpPhase::Cancelled;
            status.failure_hr = S_OK;
            status.last_error.clear();
            status.failed_path.clear();
            status.summary = l10n::Get(l10n::StringId::OperationCancelled);
        } else if (FAILED(result.error)) {
            status.phase = OpPhase::Failed;
            status.last_error = status.summary = format::FileOperationErrorText(result.error);
        } else {
            status.phase = OpPhase::Completed;
            status.percent = 100.0f;
            status.completed_items = status.total_items;
            status.failed_path.clear();
            status.summary = l10n::Get(l10n::StringId::OpCompleted);
        }
    });
}

#ifdef PULSE_OPERATION_ELEVATION_TESTING
bool VolumeLabelCodecChecksForTest() {
    OpRequest request;
    request.type = OpType::Rename;
    request.sources = {L"\\\\?\\C:\\"};
    request.new_name = L"卷标";
    const auto bytes = EncodeVolumeLabelRetry(request);
    VolumeLabelRequest decoded;
    if (!DecodeVolumeLabel(bytes, decoded) || decoded.root != L"C:\\" || decoded.label != request.new_name) return false;
    for (const auto type : {OpType::Copy, OpType::Move, OpType::CreateFolder, OpType::CreateTextFile,
        OpType::RealDelete, OpType::RecycleDelete, OpType::RestoreRecycle, OpType::BatchRename}) {
        request.type = type;
        if (!EncodeVolumeLabelRetry(request).empty()) return false;
    }
    request.type = OpType::Rename;
    request.sources = {L"C:\\ordinary.txt"};
    if (!EncodeVolumeLabelRetry(request).empty()) return false;
    request.sources = {L"\\\\server\\share\\"};
    if (!EncodeVolumeLabelRetry(request).empty()) return false;
    request.sources = {L"C:\\"};
    request.new_name = std::wstring(L"a\0b", 3);
    if (!EncodeVolumeLabelRetry(request).empty()) return false;
    request.new_name.clear();
    if (!DecodeVolumeLabel(EncodeVolumeLabelRetry(request), decoded) || !decoded.label.empty()) return false;
    auto corrupt = bytes;
    corrupt[0] = 0;
    if (DecodeVolumeLabel(corrupt, decoded)) return false;
    corrupt = bytes;
    corrupt[4] = '\\';
    if (DecodeVolumeLabel(corrupt, decoded)) return false;
    corrupt = bytes;
    corrupt.push_back(0);
    if (DecodeVolumeLabel(corrupt, decoded)) return false;
    corrupt = bytes;
    corrupt[5] = corrupt[6] = 0;
    if (DecodeVolumeLabel(corrupt, decoded) || DecodeVolumeLabel({}, decoded)) return false;
    request.new_name.assign(kMaxLabelLength + 1, L'a');
    return EncodeVolumeLabelRetry(request).empty();
}
#endif

} // namespace pulse::ops

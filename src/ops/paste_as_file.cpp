// SPDX-License-Identifier: Apache-2.0
#include "ops_manager.h"
#include "../common/file_name.h"
#include "../common/file_operation_error.h"
#include "../common/localization.h"
#include "../fs/fs_enum.h"
#include <algorithm>
#include <span>

namespace pulse::ops {
namespace {

HRESULT WriteNewFile(const std::wstring& path, std::span<const unsigned char> bytes,
                     const std::atomic_bool& stopping, const std::atomic_bool& cancel,
                     FileIdentity& identity) {
    const auto handle = CreateFileW(path.c_str(), GENERIC_WRITE | FILE_READ_ATTRIBUTES | DELETE,
        0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return HRESULT_FROM_WIN32(GetLastError());
    // Never reopen the name for cleanup. A failed write must only remove our own file.
    struct Output {
        HANDLE handle;
        bool committed = false;
        ~Output() {
            if (!committed) {
                FILE_DISPOSITION_INFO remove{TRUE};
                SetFileInformationByHandle(handle, FileDispositionInfo, &remove, sizeof(remove));
            }
            CloseHandle(handle);
        }
    } output{handle};
    while (!bytes.empty()) {
        if (stopping.load() || cancel.load()) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
        const auto chunk = static_cast<DWORD>(std::min<size_t>(bytes.size(), 1024 * 1024));
        DWORD written = 0;
        if (!WriteFile(handle, bytes.data(), chunk, &written, nullptr)) return HRESULT_FROM_WIN32(GetLastError());
        if (!written) return HRESULT_FROM_WIN32(ERROR_WRITE_FAULT);
        bytes = bytes.subspan(written);
    }
    if (!FlushFileBuffers(handle)) return HRESULT_FROM_WIN32(GetLastError());
    if (stopping.load() || cancel.load()) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
    ReadFileIdentity(handle, identity);
    output.committed = true;
    return S_OK;
}

} // namespace

void OpsManager::RunPasteAsFile(const OpRequest& req, uint64_t task_id) {
    using I = l10n::StringId;
    const auto cancelled = [&] { return stopping_.load() || shell_cancel_requested_.load(); };
    const auto path = req.sources.size() == 1 ? req.sources.front() : std::wstring{};
    HRESULT hr = E_INVALIDARG;
    std::wstring error;
    NameRetryAnchor parent;
    if (!cancelled() && !fs::IsVirtualPath(path) && path::IsValidFileName(path::FileNameOf(path))) {
        std::vector<unsigned char> bytes;
        hr = ReadClipboardContent(req.clipboard_content, bytes);
        if (FAILED(hr)) {
            if (hr == HRESULT_FROM_WIN32(ERROR_CANCELLED)) error = l10n::Get(I::ClipboardChanged);
            else if (hr != HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE) && hr != E_OUTOFMEMORY)
                error = l10n::Get(I::ClipboardReadFailed);
        } else if (!cancelled()) {
            std::vector<FileIdentity> identities(1);
            if (req.name_input) parent = NameRetryAnchor::Directory(fs::ParentPath(path));
            if (req.name_input && req.name_input->retry_anchor.Valid() && !req.name_input->retry_anchor.Matches(parent))
                hr = HRESULT_FROM_WIN32(ERROR_FILE_INVALID);
            else
                hr = WriteNewFile(fs::NormalizePath(path), bytes, stopping_, shell_cancel_requested_, identities.front());
            if (SUCCEEDED(hr)) PushUndo(req, &req.sources, &identities, nullptr, task_id);
        } else hr = HRESULT_FROM_WIN32(ERROR_CANCELLED);
    }
    const bool stopped = FAILED(hr) && cancelled();
    if (!stopped && FAILED(hr) && error.empty()) error = format::FileOperationErrorText(hr);
    SetStatus([&](OpStatus& status) {
        if (!stopped && IsNameCollision(hr)) CaptureNameConflictLocked(req, task_id, parent);
        status.active = false;
        ++status.completed_ops;
        status.phase = stopped ? OpPhase::Cancelled : FAILED(hr) ? OpPhase::Failed : OpPhase::Completed;
        status.failure_hr = stopped ? S_OK : hr;
        status.failed_path = !stopped && FAILED(hr) ? path : L"";
        status.last_error = stopped ? L"" : error;
        status.summary = stopped ? l10n::Get(I::OperationCancelled) : FAILED(hr) ? error : l10n::Get(I::OpCompleted);
        status.completed_items = SUCCEEDED(hr) ? 1 : 0;
        status.percent = SUCCEEDED(hr) ? 100.0f : -1.0f;
    });
}
} // namespace pulse::ops

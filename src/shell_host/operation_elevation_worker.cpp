// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "operation_elevation_worker.h"
#include "file_operations.h"
#include "../ops/elevated_recycle_request.h"
#include "../ops/elevated_volume_label_request.h"
#include "../ops/operation_elevation_transport.h"
#include <objbase.h>

namespace pulse::shell {
namespace {
using ops::OperationElevationResult;
using ops::OperationElevationWorkerChannel;
using ops::VolumeLabelRequest;

OperationElevationResult Apply(const VolumeLabelRequest& request, bool cancelled,
    decltype(&SetVolumeLabelW) set_label = &SetVolumeLabelW,
    decltype(&GetDriveTypeW) drive_type = &GetDriveTypeW) {
    if (cancelled) return {HRESULT_FROM_WIN32(ERROR_CANCELLED), true, false, {}};
    const UINT type = drive_type(request.root.c_str());
    if (type == DRIVE_REMOTE || type == DRIVE_UNKNOWN || type == DRIVE_NO_ROOT_DIR)
        return {E_ACCESSDENIED, false, false, {}};
    if (!set_label(request.root.c_str(), request.label.c_str())) {
        const DWORD code = GetLastError();
        return {HRESULT_FROM_WIN32(code ? code : ERROR_GEN_FAILURE), false, false, {}};
    }
    return {S_OK, false, false, {}};
}
OperationElevationResult ExecuteWorker(void*, std::span<const uint8_t> bytes,
    OperationElevationWorkerChannel& channel) {
    ipc::ShellOperationRequest recycle;
    if (ops::DecodeElevatedRecycle(bytes, recycle)) {
        const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (FAILED(initialized)) return {initialized, false, false, {}};
        ipc::ShellOperationResult completed;
        auto single = recycle;
        single.items.clear();
        for (const auto& item : recycle.items) {
            single.items = {item};
            auto result = ExecuteFileOperation(single, {[&] { return channel.IsCancelled(); }});
            completed.items.insert(completed.items.end(), result.items.begin(), result.items.end());
            completed.hr = result.hr; completed.cancelled = result.cancelled; completed.failed_path = result.failed_path;
            const bool reported = channel.ReportProgress(ipc::WriteShellOperationResult(result));
            if (!reported || FAILED(result.hr) || result.cancelled) break;
        }
        CoUninitialize();
        return {completed.hr, completed.cancelled, false, ipc::WriteShellOperationResult(completed)};
    }
    VolumeLabelRequest request;
    if (!ops::DecodeVolumeLabel(bytes, request)) return {E_INVALIDARG, false, false, {}};
    return Apply(request, channel.IsCancelled());
}
} // namespace

int RunFileOperationElevationWorker(int argc, wchar_t** argv) {
    return ops::RunOperationElevationWorker(argc, argv, {nullptr, &ExecuteWorker});
}

#ifdef PULSE_OPERATION_ELEVATION_TESTING
namespace {
unsigned test_calls = 0;
BOOL WINAPI TestSetLabel(LPCWSTR root, LPCWSTR label) {
    ++test_calls;
    return std::wstring_view(root) == L"C:\\" && std::wstring_view(label) == L"卷标";
}
UINT WINAPI FixedDrive(LPCWSTR) { return DRIVE_FIXED; }
UINT WINAPI RemoteDrive(LPCWSTR) { return DRIVE_REMOTE; }
BOOL WINAPI FailedSetLabel(LPCWSTR, LPCWSTR) { SetLastError(ERROR_ACCESS_DENIED); return FALSE; }
}
bool VolumeLabelWorkerChecksForTest() {
    const VolumeLabelRequest decoded{L"C:\\", L"卷标"};
    test_calls = 0;
    if (Apply(decoded, false, &TestSetLabel, &FixedDrive).error != S_OK || test_calls != 1) return false;
    if (!Apply(decoded, true, &TestSetLabel, &FixedDrive).cancelled || test_calls != 1) return false;
    if (Apply(decoded, false, &TestSetLabel, &RemoteDrive).error != E_ACCESSDENIED || test_calls != 1) return false;
    if (Apply(decoded, false, &FailedSetLabel, &FixedDrive).error != E_ACCESSDENIED) return false;
    return true;
}
#endif

} // namespace pulse::shell

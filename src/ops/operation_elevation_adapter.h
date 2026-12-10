// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once

#include "../ipc/file_operation_protocol.h"
#include <functional>

namespace pulse::ops {

ipc::ShellOperationResult RecycleWithElevation(const ipc::ShellOperationRequest& request, HWND owner,
    const std::function<bool()>& cancelled, const std::function<void(size_t, size_t, const std::wstring&)>& progress);
#ifdef PULSE_OPERATION_ELEVATION_TESTING
bool VolumeLabelCodecChecksForTest();
#endif

} // namespace pulse::ops

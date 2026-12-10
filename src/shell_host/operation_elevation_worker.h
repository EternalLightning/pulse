// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once

namespace pulse::shell {

int RunFileOperationElevationWorker(int argc, wchar_t** argv);
#ifdef PULSE_OPERATION_ELEVATION_TESTING
bool VolumeLabelWorkerChecksForTest();
#endif

} // namespace pulse::shell

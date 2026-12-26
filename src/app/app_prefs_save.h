// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.

#pragma once

namespace pulse::app {
// All windows share one AppPrefs. Consume a failed background write only once.
bool TakeAppPrefsSaveFailure() noexcept;
bool HasUncommittedAppPrefs() noexcept;
bool AppPrefsSaveBlocked() noexcept;

// The hook runs inside the serialized write, before replacing the isolated file.
void SetAppPrefsWriteHookForTesting(void (*hook)());
}

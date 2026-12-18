// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <windows.h>
#include <cwchar>

namespace pulse::dialog_bridge {

inline bool IsSystemPickerHost(HANDLE process) noexcept {
    wchar_t system[MAX_PATH]{}, image[MAX_PATH]{};
    const UINT length = GetSystemDirectoryW(system, ARRAYSIZE(system));
    DWORD size = ARRAYSIZE(image);
    return length && length < ARRAYSIZE(system) &&
        QueryFullProcessImageNameW(process, 0, image, &size) && size > length &&
        CompareStringOrdinal(image, length, system, length, TRUE) == CSTR_EQUAL &&
        _wcsicmp(image + length, L"\\PickerHost.exe") == 0;
}

} // namespace pulse::dialog_bridge

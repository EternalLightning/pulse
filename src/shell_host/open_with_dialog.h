// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <shlobj.h>
#include <string>

namespace pulse::shell {

inline HRESULT ShowOpenWithDialog(const std::wstring& path) {
    const OPENASINFO options{path.c_str(), nullptr, OAIF_EXEC};
    // The system chooser runs in another process. Keep Pulse enabled while it opens the file.
    return SHOpenWithDialog(nullptr, &options);
}

} // namespace pulse::shell

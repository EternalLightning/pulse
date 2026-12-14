// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once
#include <windows.h>
#include <vector>

namespace pulse::ops {

enum class ClipboardContentKind { None, Text, Image };

struct ClipboardContent {
    ClipboardContentKind kind = ClipboardContentKind::None;
    DWORD sequence = 0;
};

// Format probe only. Does not open the clipboard or trigger delayed rendering.
ClipboardContent QueryClipboardContent();

// COM-initialized worker only. Returns UTF-8 without a BOM or a PNG, and clears
// bytes on failure. A replacement clipboard cancels the request.
HRESULT ReadClipboardContent(ClipboardContent expected, std::vector<unsigned char>& bytes);

#ifdef PULSE_CLIPBOARD_CONTENT_TESTING
namespace clipboard_content_test {
DWORD Sequence();
bool Open();
void Close();
bool Has(UINT format);
HANDLE Get(UINT format);
}
#endif

} // namespace pulse::ops

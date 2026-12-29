// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

// NTFS file layout pages and logical file records, including size and last-write time.
#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <windows.h>
#include <winioctl.h>

namespace pulse::index {

struct MftFile {
    uint64_t frn = 0;
    uint64_t parent = 0;
    uint64_t size = 0;
    uint64_t mtime = 0; // FILETIME as u64
    std::wstring name;
    bool is_dir = false;
    uint8_t name_type = 0; // NTFS FILE_NAME.NameType
};

enum class MftReadStatus { Complete, Failed, Cancelled, Capped };

struct MftReadIo {
    // Fixtures supply operations without opening a live volume.
    std::function<bool(NTFS_VOLUME_DATA_BUFFER&)> query;
    std::function<bool(uint64_t, NTFS_FILE_RECORD_OUTPUT_BUFFER&, DWORD, DWORD&)> record;
    std::function<DWORD(const QUERY_FILE_LAYOUT_INPUT&, BYTE*, DWORD, DWORD&)> layout;
};

// Walk $MFT on an already-opened volume handle (FILE_READ_DATA).
// `emit` returns false to stop. `reset` discards a failed layout prefix before
// restarting from logical records. Only Complete may publish the result.
MftReadStatus EnumerateMft(HANDLE volume,
                  std::atomic<bool>* running,
                  const std::function<void(size_t)>& progress,
                  const std::function<bool(MftFile&&)>& emit,
                  const std::function<void()>& reset,
                  const MftReadIo* io = nullptr);

} // namespace pulse::index

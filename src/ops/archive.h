// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <cstddef>
#include <functional>
#include <string>
#include <optional>
#include <vector>
#include "archive_progress.h"
#include "operation_conflict.h"

namespace pulse::ops {
struct ArchiveEntry {
    std::wstring path;
    bool is_dir = false;
    uint64_t size = 0;
    bool encrypted = false;
    FILETIME mtime{};
};
enum class ArchiveOutcome { Success, Failed, Cancelled, OutputLimit, PartialListing };
// Required is encryption evidence, not a verdict that a supplied password is wrong.
enum class ArchivePasswordState { Unknown, NotRequired, Required };
struct ArchiveOperationResult {
    ArchiveOutcome outcome = ArchiveOutcome::Failed;
    std::optional<DWORD> exit_code;
    ArchivePasswordState password_state = ArchivePasswordState::Unknown;
    std::wstring error;
};
struct ArchiveFileVersion {
    DWORD volume = 0;
    uint64_t index = 0, bytes = 0, modified = 0;
    bool operator==(const ArchiveFileVersion&) const = default;
};
struct ArchiveResult : ArchiveOperationResult {
    std::vector<ArchiveEntry> entries;
    std::optional<ArchiveFileVersion> version;
};
struct ArchiveConflictDecision {
    ConflictChoice choice = ConflictChoice::Cancel;
    bool apply_to_all = false;
};
using ArchiveConflictResolver = std::function<ArchiveConflictDecision(const ConflictItemInfo&)>;
enum class ArchiveFormat { Zip, SevenZip };
struct ArchiveCompressionOptions {
    ArchiveFormat format = ArchiveFormat::Zip;
    int level = 5;
    std::wstring method;
    unsigned dictionary_mib = 0, word_size = 0, threads = 0;
    unsigned memory_limit_percent = 0;
    uint64_t solid_bytes = 0, volume_bytes = 0;
    bool disable_solid = false;
    std::wstring password;
    bool encrypt_names = false;
    bool zip_legacy_encryption = false;
};
struct ArchiveWriteResult : ArchiveOperationResult {
    std::wstring path;
};
enum class ArchiveCollision { Replace, Skip, KeepBoth };
struct ArchiveInput {
    std::wstring path;
    // A collision policy applies only to an item the user saw in the archive.
    std::optional<ArchiveCollision> collision;
};
enum class FileChecksum { Sha256, Crc32 };
struct FileChecksumResult : ArchiveOperationResult {
    std::vector<std::wstring> values;
};
#ifdef PULSE_ARCHIVE_PROCESS_TEST
struct ArchiveProcessTestResult { ArchiveOutcome outcome; std::optional<DWORD> exit_code; std::wstring output; };
ArchiveProcessTestResult RunArchiveProcessForTest(const std::wstring& executable,
    const std::vector<std::wstring>& args, size_t output_limit, const std::atomic_bool* cancel = nullptr,
    const std::function<void(std::string_view)>& progress = {});
ArchiveResult ParseArchiveListingForTest(const std::wstring& output, DWORD exit_code);
enum class ArchiveExtractionPoint { DestinationCaptured, SelectionWritten, BeforeExtract, ProcessProgress };
using ArchiveExtractionHook = std::function<void(ArchiveExtractionPoint,
    const std::wstring& destination, const std::wstring& selection)>;
ArchiveOperationResult ExtractArchiveForTest(const std::wstring& path, const std::wstring& destination,
    const ArchiveExtractionHook& hook, const std::atomic_bool* cancel = nullptr,
    const ArchiveProgressCallback& progress = {}, const std::vector<std::wstring>& selected_paths = {});
ArchiveWriteResult ExtractArchiveMemberForOpenForTest(const std::wstring& path, const std::wstring& member,
    const ArchiveExtractionHook& hook);
#endif
bool IsArchivePath(const std::wstring& path);
bool IsWritableArchivePath(const std::wstring& path);
bool IsSafeArchiveMember(const std::wstring& path);
// Blocking APIs: call from a worker, never the window thread.
ArchiveWriteResult CreateArchive(const std::wstring& path, const std::vector<std::wstring>& sources,
    const ArchiveCompressionOptions& options, bool choose_unique_name,
    const std::atomic_bool* cancel, const ArchiveProgressCallback& progress = {});
ArchiveWriteResult EditArchive(const std::wstring& path, const std::wstring& prefix,
    const std::vector<ArchiveInput>& additions, const std::vector<std::wstring>& deletions,
    const std::atomic_bool* cancel, const ArchiveProgressCallback& progress = {},
    const std::optional<ArchiveFileVersion>& expected = {});
ArchiveOperationResult TestArchive(const std::wstring& path, const std::wstring& password,
    const std::atomic_bool* cancel, const ArchiveProgressCallback& progress = {});
FileChecksumResult CalculateFileChecksums(const std::vector<std::wstring>& paths, FileChecksum algorithm,
    const std::atomic_bool* cancel, const ArchiveProgressCallback& progress = {});
ArchiveResult ListArchive(const std::wstring& path, const std::wstring& password = {},
    const std::atomic_bool* cancel = nullptr);
// Only return a path when this invocation produced the requested file in a new directory.
ArchiveWriteResult ExtractArchiveMemberForOpen(const std::wstring& path, const std::wstring& member,
    const std::wstring& password, const std::atomic_bool* cancel, const ArchiveProgressCallback& progress = {});
void CleanupOpenedArchiveMembers();
// Empty selection extracts all; a trailing slash selects a directory recursively.
// The resolver can authorize replacing or renaming colliding files. Without a
// resolver, existing files are skipped. Unsafe names and links reject the archive.
// Extracts directly to destination; failures/cancellation may leave partial output.
// A persistent journal admits only unchanged extractor-reported residuals for
// unattended replacement on retry.
// Member keys stay archive-relative. A selection root removes only the browsed directory from output paths.
ArchiveOperationResult ExtractArchive(const std::wstring& path, const std::wstring& destination,
    const std::vector<std::wstring>& selected_paths, const std::wstring& password,
    const std::atomic_bool* cancel = nullptr, const ArchiveProgressCallback& progress = {},
    const ArchiveConflictResolver& resolve_conflict = {}, const std::wstring& selection_root = {});
// Compatibility adapter; callers requiring cancellation/password details use the typed result.
bool ExtractArchive(const std::wstring& path, const std::wstring& destination,
    const std::vector<std::wstring>& selected_paths, const std::wstring& password,
    std::wstring& error, const std::atomic_bool* cancel = nullptr);
}

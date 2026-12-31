// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "../common/path_parent.h"
#include "../common/localization.h"
#include "archive.h"
#include "../common/command_line.h"
#include "../common/file_name.h"
#include "../common/file_operation_error.h"
#include "destination_guard.h"
#include "archive_paths.h"
#include "archive_retry.h"
#include "archive_tool.h"
#include <windows.h>
#include <objbase.h>
#include <mutex>
#include <algorithm>
#include <filesystem>
#include <sstream>
#include <cwctype>
#include <cwchar>
#include <utility>
#include <limits>

namespace pulse::ops {
namespace {
namespace fs = std::filesystem;
struct Handle {
    HANDLE value = INVALID_HANDLE_VALUE;
    ~Handle() { if (value != INVALID_HANDLE_VALUE && value) CloseHandle(value); }
};
std::wstring Decode(const std::string& bytes) {
    int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
    std::wstring result(static_cast<size_t>(size), L'\0');
    if (size) MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), static_cast<int>(bytes.size()), result.data(), size);
    return result;
}
std::string Encode(const std::wstring& value) {
    int size = WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    std::string result(static_cast<size_t>(size), '\0');
    if (size) WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), result.data(), size, nullptr, nullptr);
    return result;
}
fs::path Runtime() {
    std::wstring executable(32768, L'\0');
    DWORD length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    executable.resize(length);
    fs::path runtime = fs::path(executable).parent_path() / L"7zip" / L"7z.exe";
    if (fs::exists(runtime)) return runtime;
#ifdef PULSE_ARCHIVE_RUNTIME_DIR
    runtime = fs::path(PULSE_ARCHIVE_RUNTIME_DIR) / L"7z.exe";
#endif
    return runtime;
}
struct ProcessAttributes {
    LPPROC_THREAD_ATTRIBUTE_LIST value = nullptr;
    ~ProcessAttributes() {
        if (value) {
            DeleteProcThreadAttributeList(value);
            HeapFree(GetProcessHeap(), 0, value);
        }
    }
};
using ProcessResult = ArchiveToolResult;
ProcessResult Run(const std::vector<std::wstring>& args, const std::atomic_bool* cancel,
    const fs::path& exe = Runtime(), size_t max_output_bytes = 64 * 1024 * 1024,
    const std::function<void(std::string_view)>& progress = {},
    const std::wstring& directory = {}, const std::wstring& password = {}) {
    ProcessResult result;
    if (cancel && cancel->load()) { result.outcome = ArchiveOutcome::Cancelled; result.output = l10n::Get(l10n::StringId::ArchiveExtractCancelled).c_str(); return result; }
    if (!fs::exists(exe)) { result.output = l10n::Get(l10n::StringId::ArchiveRuntimeMissing).c_str(); return result; }
    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    Handle read, write, input;
    // Large listings must not stall the writer on a tiny pipe between cancellation polls.
    constexpr DWORD pipe_buffer_bytes = 256 * 1024;
    if (!CreatePipe(&read.value, &write.value, &security, pipe_buffer_bytes)) { result.output = l10n::Get(l10n::StringId::ArchiveOutputPipeFailed).c_str(); return result; }
    if (!SetHandleInformation(read.value, HANDLE_FLAG_INHERIT, 0)) { result.output = l10n::Get(l10n::StringId::ArchiveOutputPipeSetupFailed).c_str(); return result; }
    Handle progress_read, progress_write;
    if (progress && (!CreatePipe(&progress_read.value, &progress_write.value, &security, pipe_buffer_bytes) ||
        !SetHandleInformation(progress_read.value, HANDLE_FLAG_INHERIT, 0))) {
        result.output = l10n::Get(l10n::StringId::ArchiveProgressPipeFailed).c_str(); return result;
    }
    if (password.empty()) {
        input.value = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
            &security, OPEN_EXISTING, 0, nullptr);
    } else {
        Handle input_write;
        constexpr DWORD password_pipe_size = 32768;
        if (password.find_first_of(L"\r\n") != password.npos || password.find(L'\0') != password.npos ||
            !CreatePipe(&input.value, &input_write.value, &security, password_pipe_size)) {
            result.output = l10n::Get(l10n::StringId::ArchiveInputFailed);
            return result;
        }
        // The prompt reads one line from the inherited pipe. Close the write
        // side before starting the child, so a second prompt receives EOF.
        auto bytes = Encode(password + L'\n');
        DWORD written = 0;
        const bool input_ready = !bytes.empty() && bytes.size() < password_pipe_size &&
            WriteFile(input_write.value, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) &&
            written == bytes.size();
        SecureZeroMemory(bytes.data(), bytes.size());
        if (!input_ready) {
            result.output = l10n::Get(l10n::StringId::ArchiveInputFailed);
            return result;
        }
    }
    if (input.value == INVALID_HANDLE_VALUE) { result.output = l10n::Get(l10n::StringId::ArchiveInputFailed).c_str(); return result; }
    SIZE_T attribute_size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attribute_size);
    ProcessAttributes attributes;
    auto storage = static_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(HeapAlloc(GetProcessHeap(), 0, attribute_size));
    if (!storage) { result.output = l10n::Get(l10n::StringId::ArchiveProcessHandlesFailed).c_str(); return result; }
    if (!InitializeProcThreadAttributeList(storage, 1, 0, &attribute_size)) {
        HeapFree(GetProcessHeap(), 0, storage);
        result.output = l10n::Get(l10n::StringId::ArchiveProcessHandlesFailed).c_str(); return result;
    }
    attributes.value = storage;
    HANDLE inherited[] = {input.value, write.value, progress_write.value};
    if (!UpdateProcThreadAttribute(attributes.value, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
        inherited, sizeof(HANDLE) * (progress ? 3 : 2), nullptr, nullptr)) {
        result.output = l10n::Get(l10n::StringId::ArchiveProcessHandlesFailed).c_str(); return result;
    }
    std::wstring command = QuoteWindowsArgument(exe.wstring());
    for (const auto& arg : args) command += L" " + QuoteWindowsArgument(arg);
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW | STARTF_FORCEOFFFEEDBACK;
    startup.StartupInfo.wShowWindow = SW_HIDE;
    startup.StartupInfo.hStdInput = input.value;
    startup.StartupInfo.hStdError = write.value;
    startup.StartupInfo.hStdOutput = progress ? progress_write.value : write.value;
    startup.lpAttributeList = attributes.value;
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr,
        directory.empty() ? nullptr : directory.c_str(), &startup.StartupInfo, &process)) {
        const DWORD error = GetLastError();
        result.output = l10n::Get(l10n::StringId::ArchiveRuntimeStartFailed);
        result.output += L"\n" + format::FileOperationErrorText(HRESULT_FROM_WIN32(error));
        return result;
    }
    Handle process_handle{process.hProcess}, thread{process.hThread};
    CloseHandle(write.value); write.value = INVALID_HANDLE_VALUE;
    if (progress) { CloseHandle(progress_write.value); progress_write.value = INVALID_HANDLE_VALUE; }
    std::string output;
    char buffer[64 * 1024]; DWORD count = 0;
    bool cancelled = false, output_limit = false;
    for (;;) {
        if (cancel && cancel->load()) { TerminateProcess(process.hProcess, 2); cancelled = true; break; }
        DWORD progress_available = 0;
        if (progress) {
            if (PeekNamedPipe(progress_read.value, nullptr, 0, nullptr, &progress_available, nullptr) && progress_available &&
                ReadFile(progress_read.value, buffer, (std::min<DWORD>)(progress_available, sizeof(buffer)), &count, nullptr))
                progress(std::string_view(buffer, count));
            else progress({});
        }
        DWORD available = 0;
        if (PeekNamedPipe(read.value, nullptr, 0, nullptr, &available, nullptr) && available) {
            if (!ReadFile(read.value, buffer, std::min<DWORD>(available, sizeof(buffer)), &count, nullptr)) break;
            if (count > max_output_bytes - output.size()) {
                TerminateProcess(process.hProcess, 2);
                output_limit = true;
                break;
            }
            output.append(buffer, count);
        } else if (WaitForSingleObject(process.hProcess, 20) == WAIT_OBJECT_0) {
            // The process can write its final bytes while the wait is in progress.
            PeekNamedPipe(read.value, nullptr, 0, nullptr, &available, nullptr);
            if (progress) PeekNamedPipe(progress_read.value, nullptr, 0, nullptr, &progress_available, nullptr);
            if (!available && !progress_available) break;
        }
    }
    WaitForSingleObject(process.hProcess, INFINITE);
    // Cancellation can leave the extractor's final verbose member record in
    // stdout. Drain it after exit before sealing retry identities.
    if (progress) {
        DWORD available = 0;
        while (PeekNamedPipe(progress_read.value, nullptr, 0, nullptr, &available, nullptr) && available &&
            ReadFile(progress_read.value, buffer, (std::min<DWORD>)(available, sizeof(buffer)), &count, nullptr) && count)
            progress(std::string_view(buffer, count));
    }
    DWORD code = 0;
    if (GetExitCodeProcess(process.hProcess, &code)) result.exit_code = code;
    if (cancelled || output_limit) {
        result.outcome = cancelled ? ArchiveOutcome::Cancelled : ArchiveOutcome::OutputLimit;
        result.output = cancelled ? l10n::Get(l10n::StringId::ArchiveExtractCancelled).c_str() : l10n::Get(l10n::StringId::ArchiveOutputLimit).c_str();
    } else {
        result.outcome = result.exit_code == 0u ? ArchiveOutcome::Success : ArchiveOutcome::Failed;
        result.output = Decode(output);
    }
    if (result.outcome == ArchiveOutcome::Failed && result.output.find_first_not_of(L" \t\r\n") == std::wstring::npos) {
        result.output = l10n::Get(l10n::StringId::ArchiveProcessingFailed);
        if (result.exit_code)
            result.output += std::wstring(l10n::Pick(L"\n7-Zip 退出代码 ", L"\n7-Zip exit code ")) +
                std::to_wstring(*result.exit_code);
    }
    return result;
}
bool SafeName(const std::wstring& path) {
    if (path.empty() || path.front() == L'/') return false;
    std::wistringstream parts(path); std::wstring part;
    while (std::getline(parts, part, L'/')) {
        if (!pulse::path::IsValidFileName(part)) return false;
    }
    return true;
}
bool CapturePlain(DestinationGuard& guard, const fs::path& path, std::wstring& error) {
    if (!guard.Capture(path.wstring(), error)) return false;
    if (std::any_of(guard.Impacts().begin(), guard.Impacts().end(), [](const DestinationLinkImpact& impact) {
        return impact.kind != DestinationLinkKind::HardLink;
    })) { error = l10n::Get(l10n::StringId::ArchiveLinkedPath).c_str(); return false; }
    return true;
}
// Each directory stays pinned while its children are enumerated and deleted.
// A changed identity is left behind; a reparse leaf is never traversed.
bool RemoveStageTree(const fs::path& path, DestinationGuard& guard) {
    std::wstring ignored;
    if (!guard.Capture(path.wstring(), ignored) ||
        !guard.PinDirectories(pulse::path::ParentDirectory(path).wstring(), ignored)) return false;
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) return false;
    if ((attributes & FILE_ATTRIBUTE_DIRECTORY) && !(attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        if (!guard.PinDirectories(path.wstring(), ignored) || !guard.Check(path.wstring(), ignored)) return false;
        std::error_code ec;
        std::vector<fs::path> children;
        for (fs::directory_iterator child(path, ec); !ec && child != fs::directory_iterator{}; child.increment(ec))
            children.push_back(child->path());
        if (ec) return false;
        bool removed = true;
        for (const auto& child : children) removed = RemoveStageTree(child, guard) && removed;
        guard.ReleaseDirectory(path.wstring());
        if (!removed) return false;
    }
    return guard.DeleteOwnedLeaf(path.wstring(), ignored);
}
#ifdef PULSE_ARCHIVE_PROCESS_TEST
thread_local const ArchiveExtractionHook* extraction_hook = nullptr;
void ExtractionPoint(ArchiveExtractionPoint point, const fs::path& destination, const fs::path& selection = {}) {
    if (extraction_hook && *extraction_hook) (*extraction_hook)(point, destination.wstring(), selection.wstring());
}
#endif
bool CreateScratchDirectory(DestinationGuard& guard, const fs::path& root, const wchar_t* prefix,
                            fs::path& directory, std::wstring& error) {
    if (!CapturePlain(guard, root, error) || !guard.PinDirectories(root.wstring(), error)) return false;
    for (unsigned attempt = 0; attempt < 100; ++attempt) {
        const auto candidate = root / (prefix + std::to_wstring(GetCurrentProcessId()) + L"-" +
            std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(attempt));
        if (!CapturePlain(guard, candidate, error)) return false;
        auto created = DestinationGuard::CreateDirectoryLeaf(candidate.wstring(), false, error);
        if (created) {
            error.clear();
            if (!guard.AdoptCreatedLeaf(candidate.wstring(), created.get(), error) ||
                !guard.PinDirectories(candidate.wstring(), error)) return false;
            directory = candidate;
            return true;
        }
        const DWORD code = GetLastError();
        if (code != ERROR_ALREADY_EXISTS && code != ERROR_FILE_EXISTS) return false;
    }
    error = l10n::Get(l10n::StringId::ArchiveTempListDirectoryFailed);
    return false;
}

struct SelectionFile {
    DestinationGuard guard;
    fs::path directory, path;
    Handle lock;

    explicit SelectionFile(const std::shared_ptr<DestinationGuard::DirectoryLeases>& leases)
        : guard(GetFileInformationByHandleEx, leases) {}
    ~SelectionFile() {
        if (lock.value != INVALID_HANDLE_VALUE) { CloseHandle(lock.value); lock.value = INVALID_HANDLE_VALUE; }
        if (!directory.empty()) RemoveStageTree(directory, guard);
    }

    bool Create(const std::vector<std::wstring>& members, std::wstring& error) {
        wchar_t temp[MAX_PATH]{};
        const DWORD length = GetTempPathW(MAX_PATH, temp);
        if (!length || length >= MAX_PATH) { error = l10n::Get(l10n::StringId::ArchiveTempDirectoryUnavailable).c_str(); return false; }
        const fs::path root = fs::absolute(temp).lexically_normal();
        if (!CreateScratchDirectory(guard, root, L"PulseArchiveList-", directory, error)) return false;
        path = directory / L"selection.txt";
        lock.value = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (lock.value == INVALID_HANDLE_VALUE) { error = l10n::Get(l10n::StringId::ArchiveTempListCreateFailed).c_str(); return false; }
        if (!guard.AdoptCreatedLeaf(path.wstring(), lock.value, error)) return false;
        for (const auto& member : members) {
            const auto line = Encode(member) + '\n';
            DWORD written = 0;
            if (line.size() > MAXDWORD || !WriteFile(lock.value, line.data(), static_cast<DWORD>(line.size()), &written, nullptr) ||
                written != line.size()) { error = l10n::Get(l10n::StringId::ArchiveTempListWriteFailed).c_str(); return false; }
        }
        CloseHandle(lock.value);
        lock.value = INVALID_HANDLE_VALUE;
#ifdef PULSE_ARCHIVE_PROCESS_TEST
        ExtractionPoint(ArchiveExtractionPoint::SelectionWritten, directory, path);
#endif
        lock.value = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (lock.value == INVALID_HANDLE_VALUE || !guard.Check(path.wstring(), error)) {
            error = l10n::Get(l10n::StringId::ArchiveTempListIdentityUnknown).c_str(); return false;
        }
        // Check content under the read lock: identity alone cannot detect an
        // in-place edit during the write-to-read handle transition.
        for (const auto& member : members) {
            const auto expected = Encode(member) + '\n';
            std::string actual(expected.size(), '\0');
            DWORD read = 0;
            if (!ReadFile(lock.value, actual.data(), static_cast<DWORD>(actual.size()), &read, nullptr) ||
                read != actual.size() || actual != expected) {
                error = l10n::Get(l10n::StringId::ArchiveTempListChanged).c_str(); return false;
            }
        }
        char extra = 0;
        DWORD read = 0;
        if (!ReadFile(lock.value, &extra, 1, &read, nullptr) || read) {
            error = l10n::Get(l10n::StringId::ArchiveTempListChanged).c_str(); return false;
        }
        return true;
    }
};

bool ExtractionArguments(std::vector<std::wstring>& args, SelectionFile& selection_file,
                         const fs::path& target, const std::wstring& archive, bool has_password,
                         const std::vector<ArchiveEntry>* entries, std::wstring& error) {
    args = {L"x", L"-y", L"-aos", L"-spd", L"-bb1", L"-bsp1", L"-bso1", L"-bse2", L"-sccUTF-8",
        L"-scsUTF-8", L"-o" + target.wstring()};
    if (!has_password) args.push_back(L"-p");
    if (entries) {
        std::vector<std::wstring> members;
        size_t command_size = QuoteWindowsArgument(Runtime().wstring()).size() + 1 +
            QuoteWindowsArgument(archive).size() + QuoteWindowsArgument(L"--").size() + 2;
        for (const auto& arg : args) command_size += QuoteWindowsArgument(arg).size() + 1;
        for (const auto& entry : *entries) if (!entry.is_dir) {
            members.push_back(entry.path);
            command_size += QuoteWindowsArgument(L"-i!" + entry.path).size() + 1;
        }
        // CreateProcessW counts the complete command line, including the final null.
        if (command_size <= 32767) {
            for (const auto& member : members) args.push_back(L"-i!" + member);
        } else {
            if (!selection_file.Create(members, error)) return false;
            args.push_back(L"-i@" + selection_file.path.wstring());
        }
    }
    args.push_back(L"--");
    args.push_back(archive);
    return true;
}

struct StagedOutput {
    ArchiveEntry entry;
    fs::path output;
    WIN32_FILE_ATTRIBUTE_DATA existing{};
    std::optional<ConflictChoice> choice; // No decision is needed for a new file.
};

void DescribeExtractionCommitError(const fs::path& output, std::wstring& error) {
    error = l10n::Format(l10n::StringId::OperationDestinationIdentityChangedFormat, output.c_str());
}

bool CommitStagedOutput(const StagedOutput& collision, const fs::path& staged,
                              const fs::path& backup, const DestinationGuard& stage_guard,
                              DestinationGuard& destination_guard, bool& keep_scratch, std::wstring& error) {
    const auto& output = collision.output;
    auto source = stage_guard.PinLeaf(staged.wstring(), error);
    BY_HANDLE_FILE_INFORMATION staged_info{};
    if (!source || !GetFileInformationByHandle(source.get(), &staged_info) || staged_info.nNumberOfLinks != 1 ||
        (staged_info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
        ((static_cast<uint64_t>(staged_info.nFileSizeHigh) << 32) | staged_info.nFileSizeLow) != collision.entry.size) {
        error = l10n::Get(l10n::StringId::ArchiveOutputTypeInvalid);
        return false;
    }
    if (!collision.choice) {
        // Never overwrite a destination created after preflight.
        if (destination_guard.RenameLeaf(source.get(), output.wstring())) return true;
        DescribeExtractionCommitError(output, error);
        return false;
    }
    if (collision.choice == ConflictChoice::KeepBoth) {
        for (unsigned i = 2; i < 10000; ++i) {
            const auto name = output.stem().wstring() + L" (" + std::to_wstring(i) + L")" + output.extension().wstring();
            const auto copy = pulse::path::ParentDirectory(output) / name;
            if (destination_guard.RenameLeaf(source.get(), copy.wstring())) return true;
            const DWORD code = GetLastError();
            if (code != ERROR_ALREADY_EXISTS && code != ERROR_FILE_EXISTS) break;
        }
        DescribeExtractionCommitError(output, error);
        return false;
    }
    DWORD open_error = ERROR_SUCCESS;
    auto existing = destination_guard.PinLeaf(output.wstring(), error, &open_error);
    if (!existing && open_error != ERROR_INVALID_DATA) {
        error = l10n::Format(l10n::StringId::ArchiveCheckDestinationFailedFormat, open_error) + L"\n" + output.wstring();
        return false;
    }
    BY_HANDLE_FILE_INFORMATION current{};
    if (!existing || !GetFileInformationByHandle(existing.get(), &current) ||
        current.nFileSizeHigh != collision.existing.nFileSizeHigh || current.nFileSizeLow != collision.existing.nFileSizeLow ||
        CompareFileTime(&current.ftLastWriteTime, &collision.existing.ftLastWriteTime) != 0 ||
        current.dwFileAttributes != collision.existing.dwFileAttributes) {
        DescribeExtractionCommitError(output, error);
        return false;
    }
    if (!destination_guard.Check(pulse::path::ParentDirectory(output).wstring(), error)) return false;
    if (!stage_guard.RenameLeaf(existing.get(), backup.wstring())) {
        DescribeExtractionCommitError(output, error);
        return false;
    }
    if (destination_guard.RenameLeaf(source.get(), output.wstring())) {
        if (current.dwFileAttributes & FILE_ATTRIBUTE_READONLY) {
            FILE_DISPOSITION_INFO_EX remove{FILE_DISPOSITION_FLAG_DELETE | FILE_DISPOSITION_FLAG_IGNORE_READONLY_ATTRIBUTE};
            SetFileInformationByHandle(existing.get(), FileDispositionInfoEx, &remove, sizeof(remove));
        }
        // The captured reference now refers to the backup. Release it before
        // cleanup so Windows can remove the file and its parent directory.
        destination_guard.ForgetLeaf(output.wstring());
        return true;
    }
    DescribeExtractionCommitError(output, error);
    if (!destination_guard.RenameLeaf(existing.get(), output.wstring())) {
        keep_scratch = true;
        error += l10n::Pick(L"\n原文件已保留在：\n", L"\nThe original file was kept at:\n") + backup.wstring();
    }
    return false;
}

ArchiveResult ParseListing(ProcessResult run);
std::wstring ListingDiagnostic(const std::wstring& output) {
    // A failed ZIP scan can emit thousands of SLT records instead of a diagnostic.
    if (output.find(L"Path = ") != std::wstring::npos &&
        output.find(L"\nFolder = ") != std::wstring::npos)
        return l10n::Get(l10n::StringId::ArchiveDirectoryDamaged).c_str();
    constexpr size_t limit = 1024;
    return output.size() <= limit ? output : output.substr(0, limit) + L"\n…";
}
}
#ifdef PULSE_ARCHIVE_PROCESS_TEST
ArchiveProcessTestResult RunArchiveProcessForTest(const std::wstring& executable,
    const std::vector<std::wstring>& args, size_t output_limit, const std::atomic_bool* cancel,
    const std::function<void(std::string_view)>& progress) {
    auto result = Run(args, cancel, fs::path(executable), output_limit, progress);
    return {result.outcome, result.exit_code, std::move(result.output)};
}
ArchiveResult ParseArchiveListingForTest(const std::wstring& output, DWORD exit_code) {
    return ParseListing({exit_code == 0u ? ArchiveOutcome::Success : ArchiveOutcome::Failed, exit_code, output});
}
#endif
ArchiveToolResult RunArchiveTool(std::vector<std::wstring> args, const std::atomic_bool* cancel,
    const ArchiveProgressCallback& progress, const std::wstring& directory, const std::wstring& password,
    uint64_t input_bytes) {
    if (args.empty()) return {};
    args.insert(args.begin() + 1, L"-sccUTF-8");
    if (!progress) return Run(args, cancel, Runtime(), 1024 * 1024, {}, directory, password);
    args.insert(args.begin() + 1, {L"-bso2", L"-bse2", L"-bsp1"});
    ArchiveProgressTracker tracker;
    tracker.Begin(ArchivePhase::Extracting, input_bytes, 0, GetTickCount64());
    return Run(args, cancel, Runtime(), 1024 * 1024, [&](std::string_view chunk) {
        tracker.Feed(chunk, GetTickCount64());
        progress(tracker.Status());
    }, directory, password);
}
bool IsArchivePath(const std::wstring& path) {
    std::wstring extension = fs::path(path).extension().wstring();
    std::transform(extension.begin(), extension.end(), extension.begin(), [](wchar_t c) { return static_cast<wchar_t>(towlower(c)); });
    return extension == L".zip" || extension == L".7z" || extension == L".rar" || extension == L".001" ||
        extension == L".tar" || extension == L".tgz" || extension == L".gz" ||
        extension == L".bz2" || extension == L".xz" || extension == L".cab" ||
        extension == L".tbz2" || extension == L".txz" || extension == L".zst";
}
bool IsSafeArchiveMember(const std::wstring& path) {
    std::wstring normalized = path;
    NormalizeArchiveKey(normalized);
    if (!normalized.empty() && normalized.back() == L'/') normalized.pop_back();
    return SafeName(normalized);
}
ArchiveResult ListArchive(const std::wstring& path, const std::wstring& password, const std::atomic_bool* cancel) {
    Handle lease;
    BY_HANDLE_FILE_INFORMATION info{};
    if (IsWritableArchivePath(path)) {
        lease.value = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ, nullptr,
            OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    }
    const bool version_known = lease.value != INVALID_HANDLE_VALUE &&
        GetFileInformationByHandle(lease.value, &info) &&
        !(info.dwFileAttributes & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
        info.nNumberOfLinks == 1;
    std::vector<std::wstring> args{L"l", L"-slt", L"-ba", L"-sccUTF-8", L"-bd"};
    if (password.empty()) args.push_back(L"-p");
    args.insert(args.end(), {L"--", path});
    auto run = Run(args, cancel, Runtime(), 64 * 1024 * 1024, {}, {}, password);
    auto result = ParseListing(std::move(run));
    if (version_known && result.outcome == ArchiveOutcome::Success) result.version = ArchiveVersion(info);
    if (cancel && cancel->load()) {
        result.outcome = ArchiveOutcome::Cancelled;
        result.password_state = ArchivePasswordState::Unknown;
        result.entries.clear(); result.error = l10n::Get(l10n::StringId::ArchiveExtractCancelled).c_str();
    }
    return result;
}
namespace {
ArchiveResult ParseListing(ProcessResult run) {
    ArchiveResult result;
    result.outcome = run.outcome;
    result.exit_code = run.exit_code;
    const bool recovering = run.outcome == ArchiveOutcome::Failed &&
        (run.exit_code == 1u || run.exit_code == 2u) &&
        run.output.find(L"Descriptor_ERROR") != std::wstring::npos;
    if (run.outcome != ArchiveOutcome::Success && !recovering) {
        result.error = ListingDiagnostic(run.output);
        return result;
    }
    result.password_state = ArchivePasswordState::NotRequired;
    std::wistringstream lines(run.output); std::wstring line;
    ArchiveEntry entry; bool has_path = false, unsafe = false;
    bool has_folder = false, has_size = false, has_encrypted = false;
    bool local_record = false, descriptor_error = false, damaged_local_record = false;
    auto flush = [&]() {
        if (!has_path) return;
        NormalizeArchiveKey(entry.path);
        while (!entry.path.empty() && entry.path.back() == L'/') entry.path.pop_back();
        if (!SafeName(entry.path)) unsafe = true;
        damaged_local_record |= local_record && descriptor_error;
        if (entry.is_dir) entry.path += L'/';
        if (!recovering || (has_folder && (entry.is_dir || has_size) && has_encrypted &&
                            local_record && !descriptor_error))
            result.entries.push_back(std::move(entry));
        entry = {}; has_path = false;
        has_folder = has_size = has_encrypted = local_record = descriptor_error = false;
    };
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        if (line.empty()) { flush(); continue; }
        if (line.starts_with(L"Path = ")) { flush(); entry.path = line.substr(7); has_path = true; }
        else if (line.starts_with(L"Size = ")) {
            const auto value = line.substr(7);
            try {
                size_t used = 0;
                if (!value.empty() && value.front() >= L'0' && value.front() <= L'9') {
                    entry.size = std::stoull(value, &used);
                    has_size = used == value.size();
                }
            } catch (...) { has_size = false; }
            if (!has_size && !recovering) unsafe = true;
        }
        else if (line.starts_with(L"Modified = ")) {
            SYSTEMTIME local_time{};
            FILETIME local_file_time{};
            if (swscanf_s(line.c_str() + 11, L"%hu-%hu-%hu %hu:%hu:%hu", &local_time.wYear,
                &local_time.wMonth, &local_time.wDay, &local_time.wHour, &local_time.wMinute,
                &local_time.wSecond) == 6 && SystemTimeToFileTime(&local_time, &local_file_time)) {
                LocalFileTimeToFileTime(&local_file_time, &entry.mtime);
            }
        }
        else if (line == L"Folder = +" || line == L"Folder = -") {
            has_folder = true;
            entry.is_dir = line == L"Folder = +";
        }
        else if (line.starts_with(L"Characteristics = ")) {
            const auto value = line.substr(18);
            local_record = value == L"Local" || value.starts_with(L"Local ");
            const auto marker = value.find(L"Descriptor_ERROR");
            descriptor_error = marker != std::wstring::npos &&
                (marker == 0 || value[marker - 1] == L' ') &&
                (marker + 16 == value.size() || value[marker + 16] == L' ');
        }
        else if (line.starts_with(L"Attributes = ")) {
            const auto value = line.substr(13);
            if (value.find(L'D') != std::wstring::npos || value.starts_with(L"d") || value.find(L" d") != std::wstring::npos) entry.is_dir = true;
            if (value.find(L'L') != std::wstring::npos || value.starts_with(L"l") || value.find(L" l") != std::wstring::npos) unsafe = true;
        } else if ((line.starts_with(L"Symbolic Link = ") && line.size() > 16) ||
            (line.starts_with(L"Hard Link = ") && line.size() > 12) ||
            (line.starts_with(L"Copy Link = ") && line.size() > 12)) unsafe = true;
        // Anti-items can delete target paths instead of extracting ordinary data.
        else if (line == L"Anti = +") unsafe = true;
        else if (has_path && (line == L"Encrypted = +" || line == L"Encrypted = -")) {
            has_encrypted = true;
            entry.encrypted = line == L"Encrypted = +";
            if (entry.encrypted) result.password_state = ArchivePasswordState::Required;
        }
    }
    flush();
    if (unsafe) {
        result.outcome = ArchiveOutcome::Failed;
        result.entries.clear(); result.error = l10n::Get(l10n::StringId::ArchiveUnsafeEntries).c_str();
    } else if (recovering) {
        if (damaged_local_record && !result.entries.empty()) {
            result.outcome = ArchiveOutcome::PartialListing;
            result.error = l10n::Get(l10n::StringId::ArchivePartialListing).c_str();
        } else {
            result.entries.clear();
            result.password_state = ArchivePasswordState::Unknown;
            result.error = ListingDiagnostic(run.output);
        }
    }
    return result;
}
}
namespace {
struct OpenedDirectory {
    DestinationGuard guard;
    fs::path root;
    ~OpenedDirectory() {
        if (!root.empty()) RemoveStageTree(root, guard);
    }
};
std::mutex opened_mutex;
std::vector<std::unique_ptr<OpenedDirectory>> opened_directories;

ArchiveOperationResult ExtractArchiveImpl(const std::wstring& path, const std::wstring& destination,
    const std::vector<std::wstring>& selected_paths, const std::wstring& password,
    const std::atomic_bool* cancel, const ArchiveProgressCallback& progress,
    const ArchiveConflictResolver& resolve_conflict, std::wstring* opened_path, std::wstring selection_root = {}) {
    ArchiveOperationResult result;
    ArchiveProgressTracker tracker;
    ULONGLONG last_progress = 0;
    const auto report = [&](bool force = false) {
        const auto now = GetTickCount64();
        if (progress && (force || now - last_progress >= 100)) {
            progress(tracker.Status());
            last_progress = now;
        }
    };
    report(true);
    auto& error = result.error;
    if (cancel && cancel->load()) {
        result.outcome = ArchiveOutcome::Cancelled; error = l10n::Get(l10n::StringId::ArchiveExtractCancelled).c_str(); return result;
    }
    // Keep the checked archive immutable until extraction finishes.
    Handle archive_lock{CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
    if (archive_lock.value == INVALID_HANDLE_VALUE) { error = l10n::Get(l10n::StringId::ArchiveReadLocked).c_str(); return result; }
    auto listing = ListArchive(path, password, cancel);
    result = static_cast<ArchiveOperationResult&>(listing);
    if (listing.outcome != ArchiveOutcome::Success) {
        if (listing.outcome == ArchiveOutcome::PartialListing) {
            result.outcome = ArchiveOutcome::Failed;
            result.error = l10n::Get(l10n::StringId::ArchiveIncompleteExtract).c_str();
        }
        return result;
    }
    result.outcome = ArchiveOutcome::Failed;
    try {
        fs::path target = fs::absolute(destination).lexically_normal();
        DestinationGuard destination_guard;
        if (!CapturePlain(destination_guard, target, error)) return result;
#ifdef PULSE_ARCHIVE_PROCESS_TEST
        ExtractionPoint(ArchiveExtractionPoint::DestinationCaptured, target);
#endif
        if (!destination_guard.PinDirectories(target.wstring(), error)) return result;
        NormalizeArchiveKey(selection_root);
        const bool relative = !selection_root.empty();
        if (relative && (selected_paths.empty() || selection_root.back() != L'/' || !IsSafeArchiveMember(selection_root))) {
            error = l10n::Get(l10n::StringId::ArchiveSelectionMissing);
            return result;
        }
        auto members = selected_paths;
        for (auto& member : members) {
            NormalizeArchiveKey(member);
            if (relative && (!member.starts_with(selection_root) || member.size() == selection_root.size())) {
                error = l10n::Get(l10n::StringId::ArchiveSelectionMissing);
                return result;
            }
        }
        std::vector<ArchiveEntry> selected;
        for (const auto& entry : listing.entries) {
            bool include = selected_paths.empty();
            for (const auto& wanted : members) {
                if (entry.path == wanted || (!wanted.empty() && wanted.back() == L'/' && entry.path.starts_with(wanted))) include = true;
            }
            if (include) selected.push_back(entry);
        }
        if (selected.empty() && !selected_paths.empty()) { error = l10n::Get(l10n::StringId::ArchiveSelectionMissing).c_str(); return result; }
        if (opened_path && (selected.size() != 1 || selected.front().is_dir)) {
            error = l10n::Get(l10n::StringId::ArchiveOpenFailed);
            return result;
        }
        const auto output_path = [&](const ArchiveEntry& entry) {
            return ArchiveMemberPath(target, entry.path.substr(selection_root.size()));
        };
        for (const auto& entry : relative ? selected : listing.entries) {
            const auto first = fs::path(entry.path.substr(selection_root.size())).begin()->wstring();
            if (pulse::path::EqualInsensitive(first, ArchiveRetry::kName)) {
                error = l10n::Get(l10n::StringId::ArchiveRecoveryNameConflict).c_str(); return result;
            }
        }
        const auto cancelled = [&] {
            if (!cancel || !cancel->load()) return false;
            result.outcome = ArchiveOutcome::Cancelled;
            error = l10n::Get(l10n::StringId::ArchiveExtractCancelled);
            return true;
        };
        if (cancelled() || !destination_guard.EnsureDirectories(target.wstring(), error)) return result;
        ArchiveRetry retry;
        if (!retry.Open(target, path, error, !opened_path) || cancelled()) return result;
        if (!relative && !opened_path && !retry.Recover(selected, destination_guard, error, cancel)) {
            cancelled();
            return result;
        }
        std::vector<ArchiveEntry> pending;
        std::vector<StagedOutput> collisions;
        std::vector<StagedOutput> staged_outputs;
        uint64_t total_bytes = 0, staged_bytes = 0;
        // Check every selected endpoint before creating directories or launching 7-Zip.
        for (const auto& entry : selected) {
            if (cancel && cancel->load()) { result.outcome = ArchiveOutcome::Cancelled; error = l10n::Get(l10n::StringId::ArchiveExtractCancelled).c_str(); return result; }
            const auto output = output_path(entry);
            if (!CapturePlain(destination_guard, output, error)) return result;
            const DWORD attributes = GetFileAttributesW(output.c_str());
            if (attributes != INVALID_FILE_ATTRIBUTES) {
                if (entry.is_dir && !(attributes & FILE_ATTRIBUTE_DIRECTORY)) {
                    error = l10n::Get(l10n::StringId::ArchiveDirectoryFileConflict).c_str(); return result;
                }
                if (!entry.is_dir) {
                    if (opened_path) {
                        error = l10n::Get(l10n::StringId::ArchiveOpenFailed);
                        return result;
                    }
                    if (!resolve_conflict) continue;
                    if (attributes & FILE_ATTRIBUTE_DIRECTORY) {
                        error = l10n::Get(l10n::StringId::ArchiveOutputTypeInvalid);
                        return result;
                    }
                    auto& collision = collisions.emplace_back(StagedOutput{entry, output});
                    if (!destination_guard.PinDirectories(pulse::path::ParentDirectory(output).wstring(), error)) return result;
                    if (!GetFileAttributesExW(output.c_str(), GetFileExInfoStandard, &collision.existing) ||
                        !destination_guard.Check(output.wstring(), error)) {
                        DescribeExtractionCommitError(output, error);
                        return result;
                    }
                    continue;
                }
            } else {
                const DWORD code = GetLastError();
                if (code != ERROR_FILE_NOT_FOUND && code != ERROR_PATH_NOT_FOUND) {
                    error = l10n::Format(l10n::StringId::ArchiveCheckDestinationFailedFormat, code); return result;
                }
            }
            if (!entry.is_dir) {
                auto& bytes = relative ? staged_bytes : total_bytes;
                if (entry.size > (std::numeric_limits<uint64_t>::max)() - bytes) {
                    error = l10n::Get(l10n::StringId::ArchiveSizeUnsupported).c_str(); return result;
                }
                bytes += entry.size;
            }
            if (relative && !entry.is_dir) staged_outputs.push_back({entry, output});
            else pending.push_back(entry);
        }
        if (!destination_guard.EnsureDirectories(target.wstring(), error)) return result;
        for (const auto& entry : pending) {
            if (cancel && cancel->load()) { result.outcome = ArchiveOutcome::Cancelled; error = l10n::Get(l10n::StringId::ArchiveExtractCancelled).c_str(); return result; }
            const auto output = output_path(entry);
            const auto directory = entry.is_dir ? output : pulse::path::ParentDirectory(output);
            if (!destination_guard.EnsureDirectories(directory.wstring(), error)) return result;
        }
        for (const auto& file : staged_outputs) {
            if (cancelled() || !destination_guard.EnsureDirectories(
                pulse::path::ParentDirectory(file.output).wstring(), error)) return result;
        }
        const bool files = std::any_of(pending.begin(), pending.end(), [](const auto& entry) { return !entry.is_dir; });
        tracker.Begin(ArchivePhase::Extracting, total_bytes, pending.size(), GetTickCount64());
        report(true);
        if (cancel && cancel->load()) { result.outcome = ArchiveOutcome::Cancelled; error = l10n::Get(l10n::StringId::ArchiveExtractCancelled).c_str(); return result; }
        if (files) {
            std::vector<std::wstring> args;
            SelectionFile selection_file(destination_guard.SharedDirectoryLeases());
            if (!ExtractionArguments(args, selection_file, target, path, !password.empty(),
                selected_paths.empty() && collisions.empty() ? nullptr : &pending, error)) return result;
            if (opened_path) args.insert(args.begin() + 1, L"-ssc");
#ifdef PULSE_ARCHIVE_PROCESS_TEST
            ExtractionPoint(ArchiveExtractionPoint::BeforeExtract, target, selection_file.path);
#endif
            // Keep directory leases throughout the child process. -aos skips existing
            // files for extract-all and collisions observed after our preflight.
            for (const auto& entry : pending) {
                const auto output = output_path(entry);
                const auto directory = entry.is_dir ? output : pulse::path::ParentDirectory(output);
                if (!destination_guard.Check(directory.wstring(), error)) return result;
            }
            if (!retry.Begin(pending, error)) return result;
            auto run = Run(args, cancel, Runtime(), 64 * 1024 * 1024,
                [&](std::string_view chunk) {
                    retry.Feed(chunk);
#ifdef PULSE_ARCHIVE_PROCESS_TEST
                    ExtractionPoint(ArchiveExtractionPoint::ProcessProgress, target, selection_file.path);
#endif
                    tracker.Feed(chunk, GetTickCount64());
                    report();
                }, {}, password);
            result.exit_code = run.exit_code;
            if (run.outcome != ArchiveOutcome::Success) {
                result.outcome = run.outcome; error = std::move(run.output);
                std::wstring journal_error;
                if (!retry.Finish(false, journal_error)) error += L"\n" + journal_error;
                return result;
            }
            if (cancel && cancel->load()) {
                result.outcome = ArchiveOutcome::Cancelled; error = l10n::Get(l10n::StringId::ArchiveExtractCancelled).c_str();
                std::wstring journal_error;
                if (!retry.Finish(false, journal_error)) error += L"\n" + journal_error;
                return result;
            }
            for (const auto& entry : pending) {
                const auto output = output_path(entry);
                const auto directory = entry.is_dir ? output : pulse::path::ParentDirectory(output);
                if (!destination_guard.Check(directory.wstring(), error)) return result;
                const DWORD attributes = GetFileAttributesW(output.c_str());
                if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
                    (entry.is_dir != ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0))) {
                    error = l10n::Get(l10n::StringId::ArchiveOutputTypeInvalid).c_str(); return result;
                }
            }
        }
        if (opened_path && !retry.Produced(selected.front())) {
            error = l10n::Get(l10n::StringId::ArchiveOpenFailed);
            return result;
        }
        if (!retry.Finish(true, error)) return result;
        std::optional<ConflictChoice> apply_all;
        // 7-Zip needs the full archive key. Publish rebased files through the same
        // guarded, same-volume staging area used for approved replacements.
        for (size_t index = 0; index < collisions.size(); ++index) {
            auto& collision = collisions[index];
            if (!apply_all && !(cancel && cancel->load())) {
                ConflictItemInfo conflict;
                conflict.source = ArchiveMemberPath(path, collision.entry.path).wstring();
                conflict.destination = collision.output.wstring();
                conflict.source_size = collision.entry.size;
                conflict.source_modified = collision.entry.mtime;
                conflict.destination_size = (static_cast<uint64_t>(collision.existing.nFileSizeHigh) << 32) |
                    collision.existing.nFileSizeLow;
                conflict.destination_modified = collision.existing.ftLastWriteTime;
                conflict.remaining = collisions.size() - index;
                const auto decision = resolve_conflict(conflict);
                collision.choice = decision.choice;
                if (decision.apply_to_all) apply_all = decision.choice;
            } else if (apply_all) {
                collision.choice = *apply_all;
            }
            if ((cancel && cancel->load()) || collision.choice == ConflictChoice::Cancel) {
                result.outcome = ArchiveOutcome::Cancelled;
                error = l10n::Get(l10n::StringId::ArchiveExtractCancelled);
                return result;
            }
            if (collision.choice == ConflictChoice::Replace || collision.choice == ConflictChoice::KeepBoth) {
                if (collision.entry.size > (std::numeric_limits<uint64_t>::max)() - total_bytes - staged_bytes) {
                    error = l10n::Get(l10n::StringId::ArchiveSizeUnsupported);
                    return result;
                }
                staged_bytes += collision.entry.size;
                staged_outputs.push_back(std::move(collision));
            }
        }
        if (!staged_outputs.empty()) {
            std::vector<ArchiveEntry> staged_entries;
            staged_entries.reserve(staged_outputs.size());
            for (const auto& file : staged_outputs) staged_entries.push_back(file.entry);
            // Decode replacements before touching the user's originals. The
            // stage shares the destination volume so publication uses renames.
            struct ConflictStage {
                DestinationGuard guard;
                fs::path root;
                bool keep = false;
                ~ConflictStage() { if (!root.empty() && !keep) RemoveStageTree(root, guard); }
            } stage{DestinationGuard(GetFileInformationByHandleEx, destination_guard.SharedDirectoryLeases()), {}};
            if (!CreateScratchDirectory(stage.guard, target, L".pulse-extract-", stage.root, error)) return result;
            const auto payload = stage.root / L"payload";
            const auto backups = stage.root / L"original";
            for (const auto& directory : {payload, backups}) {
                if (!CapturePlain(stage.guard, directory, error) ||
                    !stage.guard.EnsureDirectories(directory.wstring(), error)) return result;
            }
            SelectionFile selection_file(destination_guard.SharedDirectoryLeases());
            std::vector<std::wstring> args;
            if (!ExtractionArguments(args, selection_file, payload, path, !password.empty(), &staged_entries, error))
                return result;
            tracker.Begin(ArchivePhase::Extracting, staged_bytes, staged_entries.size(), GetTickCount64());
            report(true);
            const auto run = Run(args, cancel, Runtime(), 64 * 1024 * 1024,
                [&](std::string_view chunk) {
                    tracker.Feed(chunk, GetTickCount64());
                    report();
                }, {}, password);
            result.exit_code = run.exit_code;
            if (run.outcome != ArchiveOutcome::Success) {
                result.outcome = run.outcome;
                error = run.output;
                return result;
            }
            for (size_t index = 0; index < staged_outputs.size(); ++index) {
                const auto& collision = staged_outputs[index];
                if (cancel && cancel->load()) {
                    result.outcome = ArchiveOutcome::Cancelled;
                    error = l10n::Get(l10n::StringId::ArchiveExtractCancelled);
                    return result;
                }
                const auto staged = ArchiveMemberPath(payload, collision.entry.path);
                if (!CapturePlain(stage.guard, staged, error) ||
                    !stage.guard.PinDirectories(pulse::path::ParentDirectory(staged).wstring(), error) ||
                    !CommitStagedOutput(collision, staged, backups / std::to_wstring(index),
                        stage.guard, destination_guard, stage.keep, error)) return result;
            }
        }
        if (opened_path) *opened_path = ArchiveMemberPath(target, selected.front().path).wstring();
        result.outcome = ArchiveOutcome::Success;
        tracker.Begin(ArchivePhase::Completed, total_bytes + staged_bytes,
            pending.size() + staged_outputs.size(), GetTickCount64());
        tracker.Advance(total_bytes + staged_bytes, pending.size() + staged_outputs.size(), {}, GetTickCount64());
        report(true);
        return result;
    } catch (const fs::filesystem_error& exception) { error = l10n::Format(l10n::StringId::ArchiveFilesystemErrorFormat, Decode(exception.what()).c_str()); return result; }
}
}

ArchiveOperationResult ExtractArchive(const std::wstring& path, const std::wstring& destination,
    const std::vector<std::wstring>& selected_paths, const std::wstring& password,
    const std::atomic_bool* cancel, const ArchiveProgressCallback& progress,
    const ArchiveConflictResolver& resolve_conflict, const std::wstring& selection_root) {
    return ExtractArchiveImpl(path, destination, selected_paths, password, cancel, progress, resolve_conflict, nullptr, selection_root);
}

ArchiveWriteResult ExtractArchiveMemberForOpen(const std::wstring& path, const std::wstring& member,
    const std::wstring& password, const std::atomic_bool* cancel, const ArchiveProgressCallback& progress) {
    ArchiveWriteResult result;
    auto directory = std::make_unique<OpenedDirectory>();
    std::error_code error;
    const auto temp = fs::temp_directory_path(error);
    GUID id{};
    wchar_t name[40]{};
    if (error || FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, name, ARRAYSIZE(name))) {
        result.error = l10n::Get(l10n::StringId::ArchiveTempDirectoryUnavailable);
        return result;
    }
    const auto prefix = std::wstring(L"PulseArchive-") + name + L"-";
    if (!CreateScratchDirectory(directory->guard, temp, prefix.c_str(), directory->root, result.error)) return result;
    static_cast<ArchiveOperationResult&>(result) = ExtractArchiveImpl(path, directory->root.wstring(),
        {member}, password, cancel, progress, {}, &result.path);
    if (result.outcome == ArchiveOutcome::Success) {
        directory->guard.ReleaseDirectories();
        const std::lock_guard lock(opened_mutex);
        opened_directories.push_back(std::move(directory));
    }
    return result;
}

void CleanupOpenedArchiveMembers() {
    std::vector<std::unique_ptr<OpenedDirectory>> owned;
    const std::lock_guard lock(opened_mutex);
    owned.swap(opened_directories);
}
#ifdef PULSE_ARCHIVE_PROCESS_TEST
ArchiveWriteResult ExtractArchiveMemberForOpenForTest(const std::wstring& path, const std::wstring& member,
    const ArchiveExtractionHook& hook) {
    const auto* previous = extraction_hook;
    extraction_hook = &hook;
    auto result = ExtractArchiveMemberForOpen(path, member, {}, nullptr);
    extraction_hook = previous;
    return result;
}

ArchiveOperationResult ExtractArchiveForTest(const std::wstring& path, const std::wstring& destination,
    const ArchiveExtractionHook& hook, const std::atomic_bool* cancel, const ArchiveProgressCallback& progress,
    const std::vector<std::wstring>& selected_paths) {
    struct Restore {
        const ArchiveExtractionHook* previous = extraction_hook;
        ~Restore() { extraction_hook = previous; }
    } restore;
    extraction_hook = &hook;
    return ExtractArchive(path, destination, selected_paths, L"", cancel, progress);
}
#endif
bool ExtractArchive(const std::wstring& path, const std::wstring& destination,
    const std::vector<std::wstring>& selected_paths, const std::wstring& password, std::wstring& error,
    const std::atomic_bool* cancel) {
    auto result = ExtractArchive(path, destination, selected_paths, password, cancel);
    error = std::move(result.error);
    return result.outcome == ArchiveOutcome::Success;
}
}

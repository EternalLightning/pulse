// SPDX-License-Identifier: Apache-2.0
#include "git_status.h"
#include "../common/command_line.h"
#include "../common/path_utils.h"
#include <windows.h>
#include <algorithm>
#include <cwchar>
#include <optional>

namespace pulse::fs {
namespace {

struct Handle {
    HANDLE value = nullptr;
    ~Handle() { Close(); }
    void Close() {
        if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value);
        value = nullptr;
    }
};

struct ProcessAttributes {
    LPPROC_THREAD_ATTRIBUTE_LIST storage = nullptr;
    bool initialized = false;
    ~ProcessAttributes() {
        if (initialized) DeleteProcThreadAttributeList(storage);
        if (storage) HeapFree(GetProcessHeap(), 0, storage);
    }
};

std::wstring GitExecutable() {
    const DWORD length = GetEnvironmentVariableW(L"PATH", nullptr, 0);
    if (!length) return {};
    std::wstring search_paths(length, L'\0');
    const DWORD copied = GetEnvironmentVariableW(L"PATH", search_paths.data(), length);
    if (!copied || copied >= length) return {};
    std::wstring executable(32768, L'\0');
    const DWORD found = SearchPathW(search_paths.c_str(), L"git.exe", nullptr,
        static_cast<DWORD>(executable.size()), executable.data(), nullptr);
    if (!found || found >= executable.size()) return {};
    executable.resize(found);
    return executable;
}

std::wstring GitEnvironment() {
    auto* environment = GetEnvironmentStringsW();
    if (!environment) return {};
    struct Environment {
        LPWCH value;
        ~Environment() { FreeEnvironmentStringsW(value); }
    } owned{environment};
    std::wstring block;
    for (auto* entry = environment; *entry; entry += wcslen(entry) + 1) {
        // A shell can be operating on a different index/worktree or have tracing enabled.
        if (_wcsnicmp(entry, L"GIT_", 4) != 0) block.append(entry, wcslen(entry) + 1);
    }
    block += L'\0';
    return block;
}

std::optional<std::string> GitOutput(const std::wstring& folder, const std::function<bool()>& cancelled) {
    if (cancelled()) return std::nullopt;
    const auto git = GitExecutable();
    if (git.empty() || cancelled()) return std::nullopt;

    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    Handle read, write, input, error;
    if (!CreatePipe(&read.value, &write.value, &security, 0) ||
        !SetHandleInformation(read.value, HANDLE_FLAG_INHERIT, 0)) return std::nullopt;
    input.value = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &security,
        OPEN_EXISTING, 0, nullptr);
    error.value = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &security,
        OPEN_EXISTING, 0, nullptr);
    if (input.value == INVALID_HANDLE_VALUE || error.value == INVALID_HANDLE_VALUE) return std::nullopt;

    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    ProcessAttributes attributes;
    attributes.storage = static_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(HeapAlloc(GetProcessHeap(), 0, size));
    if (!attributes.storage || !InitializeProcThreadAttributeList(attributes.storage, 1, 0, &size))
        return std::nullopt;
    attributes.initialized = true;
    HANDLE inherited[]{input.value, error.value, write.value};
    if (!UpdateProcThreadAttribute(attributes.storage, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
            inherited, sizeof(inherited), nullptr, nullptr)) return std::nullopt;

    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = input.value;
    startup.StartupInfo.hStdError = error.value;
    startup.StartupInfo.hStdOutput = write.value;
    startup.lpAttributeList = attributes.storage;
    Handle job{CreateJobObjectW(nullptr, nullptr)};
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job.value || !SetInformationJobObject(job.value, JobObjectExtendedLimitInformation,
            &limits, sizeof(limits))) return std::nullopt;
    std::wstring command = QuoteWindowsArgument(git) +
        L" --no-optional-locks -c core.fsmonitor= -c core.longpaths=true -C " + QuoteWindowsArgument(folder) +
        L" status --porcelain=v1 -z --untracked-files=normal --renames --ignore-submodules=dirty -- .";
    auto environment = GitEnvironment();
    PROCESS_INFORMATION process{};
    if (environment.empty() || cancelled() ||
        !CreateProcessW(git.c_str(), command.data(), nullptr, nullptr, TRUE,
            CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT,
            environment.data(), nullptr, &startup.StartupInfo, &process))
        return std::nullopt;
    Handle child{process.hProcess}, thread{process.hThread};
    if (!AssignProcessToJobObject(job.value, child.value) || ResumeThread(thread.value) == DWORD(-1)) {
        TerminateProcess(child.value, ERROR_CANCELLED);
        return std::nullopt;
    }
    write.Close();

    constexpr size_t kMaxOutputBytes = 16 * 1024 * 1024;
    const ULONGLONG deadline = GetTickCount64() + 2500;
    std::string output;
    char buffer[16384];
    for (;;) {
        if (cancelled() || GetTickCount64() >= deadline) break;
        DWORD available = 0;
        if (!PeekNamedPipe(read.value, nullptr, 0, nullptr, &available, nullptr) &&
            GetLastError() != ERROR_BROKEN_PIPE) break;
        if (available) {
            DWORD bytes = 0;
            if (!ReadFile(read.value, buffer, std::min<DWORD>(available, sizeof(buffer)), &bytes, nullptr) ||
                bytes > kMaxOutputBytes - output.size()) break;
            output.append(buffer, bytes);
            continue;
        }
        const DWORD wait = WaitForSingleObject(child.value, 15);
        if (wait == WAIT_TIMEOUT) continue;
        if (wait != WAIT_OBJECT_0) break;
        // Git may write its last record between the pipe check and process exit.
        if (PeekNamedPipe(read.value, nullptr, 0, nullptr, &available, nullptr) && available) continue;
        DWORD code = 0;
        if (!GetExitCodeProcess(child.value, &code) || code != 0) return std::nullopt;
        return output;
    }
    return std::nullopt;
}

wchar_t StatusCode(char index, char tree) {
    if (index == '?' && tree == '?') return L'U';
    if (index == 'U' || tree == 'U' || (index == tree && (index == 'A' || index == 'D'))) return L'!';
    if (index == 'D' || tree == 'D') return L'D';
    if (index == 'R' || tree == 'R') return L'R';
    if (index == 'A' || tree == 'A' || index == 'C' || tree == 'C') return L'A';
    if (index == 'M' || tree == 'M' || index == 'T' || tree == 'T') return L'M';
    return 0;
}

void AddStatus(GitStatuses& statuses, std::string_view path_bytes, std::wstring_view folder_prefix,
               wchar_t code, bool parent_only = false) {
    if (!code || path_bytes.empty()) return;
    const auto length = static_cast<int>(path_bytes.size());
    const int chars = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path_bytes.data(), length, nullptr, 0);
    if (!chars) return;
    std::wstring path(static_cast<size_t>(chars), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path_bytes.data(), length, path.data(), chars);
    if (path.size() <= folder_prefix.size() ||
        (!folder_prefix.empty() && !pulse::path::EqualInsensitive(
            std::wstring_view(path).substr(0, folder_prefix.size()), folder_prefix))) return;
    const auto child = std::wstring_view(path).substr(folder_prefix.size());
    const auto separator = child.find(L'/');
    if (parent_only && separator == std::wstring_view::npos) return;
    const auto name = child.substr(0, separator);
    if (name.empty()) return;
    // A folder shows the highest-priority change anywhere below it.
    constexpr std::wstring_view priority = L"!DRAMU";
    auto [entry, added] = statuses.try_emplace(std::wstring(name), code);
    if (!added && priority.find(code) < priority.find(entry->second)) entry->second = code;
}

} // namespace

GitStatuses ParseGitStatuses(std::string_view output, std::wstring_view folder_prefix) {
    GitStatuses statuses;
    while (!output.empty()) {
        const auto end = output.find('\0');
        if (end == std::string_view::npos || end < 4 || output[2] != ' ') return {};
        const char index = output[0], tree = output[1];
        const auto code = StatusCode(index, tree);
        AddStatus(statuses, output.substr(3, end - 3), folder_prefix, code);
        output.remove_prefix(end + 1);
        if (index == 'R' || tree == 'R' || index == 'C' || tree == 'C') {
            const auto source_end = output.find('\0');
            if (source_end == std::string_view::npos) return {};
            if (index == 'R' || tree == 'R')
                AddStatus(statuses, output.substr(0, source_end), folder_prefix, L'R', true);
            output.remove_prefix(source_end + 1);
        }
    }
    return statuses;
}

std::shared_ptr<const GitStatuses> ReadGitStatuses(const std::wstring& root, const std::wstring& folder,
    const std::function<bool()>& cancelled) {
    const auto repo_path = pulse::path::StripExtendedPathPrefix(root);
    const auto working_path = pulse::path::StripExtendedPathPrefix(folder);
    if (repo_path.empty() || working_path.size() < repo_path.size() ||
        !pulse::path::EqualInsensitive(std::wstring_view(working_path).substr(0, repo_path.size()), repo_path))
        return {};
    std::wstring prefix = working_path.substr(repo_path.size());
    if (!prefix.empty() && repo_path.back() != L'\\') {
        if (prefix.front() != L'\\') return {};
        prefix.erase(0, 1);
    }
    std::replace(prefix.begin(), prefix.end(), L'\\', L'/');
    if (!prefix.empty() && prefix.back() != L'/') prefix += L'/';
    const auto output = GitOutput(working_path, cancelled);
    return output && !cancelled()
        ? std::make_shared<const GitStatuses>(ParseGitStatuses(*output, prefix)) : nullptr;
}

} // namespace pulse::fs

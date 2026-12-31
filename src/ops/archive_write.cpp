// SPDX-License-Identifier: Apache-2.0
#include "../common/path_parent.h"
#include "archive_paths.h"
#include "archive_tool.h"
#include "destination_guard.h"
#include "../common/file_operation_error.h"
#include "../common/localization.h"
#include "../common/path_utils.h"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <set>

namespace pulse::ops {
namespace {
namespace fs = std::filesystem;
using l10n::Pick;

bool Cancelled(const std::atomic_bool* cancel) { return cancel && cancel->load(); }

bool Equal(std::wstring_view a, std::wstring_view b) {
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()),
        TRUE) == CSTR_EQUAL;
}

bool InTree(std::wstring_view path, std::wstring_view root) {
    return Equal(path, root) ||
        (path.size() > root.size() && path[root.size()] == L'/' && Equal(path.substr(0, root.size()), root));
}

std::wstring WinError(DWORD code, const fs::path& path) {
    return format::FileOperationErrorText(HRESULT_FROM_WIN32(code)) + L"\n" + path.wstring();
}

ArchiveOperationResult Result(ArchiveToolResult tool) {
    return {tool.outcome, tool.exit_code, ArchivePasswordState::Unknown,
        tool.outcome == ArchiveOutcome::Success ? L"" : std::move(tool.output)};
}

ArchiveWriteResult WriteError(const std::atomic_bool* cancel, std::wstring text = {}) {
    return {{Cancelled(cancel) ? ArchiveOutcome::Cancelled : ArchiveOutcome::Failed,
        {}, ArchivePasswordState::Unknown, std::move(text)}, {}};
}

std::wstring NumberedName(const fs::path& name, unsigned index) {
    return name.stem().wstring() + L" (" + std::to_wstring(index) + L")" + name.extension().wstring();
}

struct Stage {
    fs::path path;
    bool keep = false;
    ~Stage() {
        if (!keep && !path.empty()) {
            std::error_code error;
            fs::remove_all(path, error);
        }
    }

    bool Create(const fs::path& parent) {
        for (unsigned attempt = 0; attempt < 100; ++attempt) {
            const auto candidate = parent / (L".pulse-archive-" + std::to_wstring(GetCurrentProcessId()) +
                L"-" + std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(attempt));
            if (CreateDirectoryW(candidate.c_str(), nullptr)) {
                path = candidate;
                return true;
            }
            if (GetLastError() != ERROR_ALREADY_EXISTS) return false;
        }
        return false;
    }
};

struct CloseFile {
    void operator()(void* handle) const { CloseHandle(handle); }
};
using File = std::unique_ptr<void, CloseFile>;

File ReadLocked(const fs::path& path, BY_HANDLE_FILE_INFORMATION& info, DWORD extra_access = 0) {
    const HANDLE raw = CreateFileW(path.c_str(), GENERIC_READ | extra_access, FILE_SHARE_READ,
        nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (raw == INVALID_HANDLE_VALUE) return {};
    File file(raw);
    if (!GetFileInformationByHandle(raw, &info)) return {};
    if ((info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT |
            FILE_ATTRIBUTE_READONLY)) || info.nNumberOfLinks != 1) {
        SetLastError(ERROR_ACCESS_DENIED);
        return {};
    }
    return file;
}

DWORD CALLBACK CopyProgress(LARGE_INTEGER, LARGE_INTEGER, LARGE_INTEGER, LARGE_INTEGER, DWORD, DWORD,
    HANDLE, HANDLE, LPVOID context) {
    return Cancelled(static_cast<const std::atomic_bool*>(context)) ? PROGRESS_CANCEL : PROGRESS_CONTINUE;
}

bool CopyInputFile(const fs::path& source, const fs::path& target, const std::atomic_bool* cancel) {
    return CopyFileExW(source.c_str(), target.c_str(), CopyProgress, const_cast<std::atomic_bool*>(cancel),
        nullptr, COPY_FILE_FAIL_IF_EXISTS) != FALSE;
}

bool PrepareInput(const fs::path& source, const fs::path& target, const std::atomic_bool* cancel,
    std::wstring& error, uint64_t* input_bytes = nullptr) {
    if (Cancelled(cancel)) return false;
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(source.c_str(), GetFileExInfoStandard, &data)) {
        error = WinError(GetLastError(), source);
        return false;
    }
    const auto attrs = data.dwFileAttributes;
    if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) || !IsSafeArchiveMember(source.filename().wstring())) {
        error = l10n::Get(l10n::StringId::ArchiveUnsafeEntries) + L"\n" + source.wstring();
        return false;
    }
    if (!(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
        if (input_bytes) {
            const auto size = (uint64_t{data.nFileSizeHigh} << 32) | data.nFileSizeLow;
            *input_bytes += (std::min)(size, UINT64_MAX - *input_bytes);
        }
        if (target.empty() || CopyInputFile(source, target, cancel)) return true;
        error = WinError(GetLastError(), source);
        return false;
    }
    if (!target.empty()) fs::create_directory(target);
    for (const auto& child : fs::directory_iterator(source)) {
        if (!PrepareInput(child.path(), target.empty() ? fs::path{} : target / child.path().filename(), cancel, error, input_bytes))
            return false;
    }
    if (!target.empty()) fs::last_write_time(target, fs::last_write_time(source));
    return true;
}

bool WriteList(const fs::path& path, const std::vector<std::wstring>& names) {
    std::ofstream list(path, std::ios::binary | std::ios::trunc);
    for (const auto& name : names) {
        const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, name.data(),
            static_cast<int>(name.size()), nullptr, 0, nullptr, nullptr);
        if (!size) return false;
        std::string bytes(static_cast<size_t>(size), '\0');
        if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, name.data(), static_cast<int>(name.size()),
                bytes.data(), size, nullptr, nullptr)) return false;
        list.write(bytes.data(), size).put('\n');
    }
    list.close();
    return list.good();
}

bool ValidOptions(const ArchiveCompressionOptions& options) {
    const bool zip = options.format == ArchiveFormat::Zip;
    const auto& method = options.method;
    const bool method_allowed = method.empty() || method == L"Copy" || method == L"BZip2" ||
        (zip ? method == L"Deflate" || method == L"Deflate64" :
            method == L"LZMA" || method == L"LZMA2" || method == L"PPMd");
    const auto& password = options.password;
    return method_allowed && options.level >= 0 && options.level <= 9 &&
        options.threads <= 256 && options.memory_limit_percent <= 100 &&
        password.size() <= (zip && !options.zip_legacy_encryption ? 99u : 256u) &&
        password.find_first_of(L"\r\n") == password.npos &&
        password.find(L'\0') == password.npos &&
        (!zip || std::ranges::all_of(password, [](wchar_t value) { return value >= 32 && value <= 126; }));
}

std::vector<std::wstring> CompressionArguments(const ArchiveCompressionOptions& options) {
    const bool zip = options.format == ArchiveFormat::Zip;
    std::vector<std::wstring> args{L"a", zip ? L"-tzip" : L"-t7z", L"-mx=" + std::to_wstring(options.level),
        L"-spd", L"-scsUTF-8", L"-y"};
    if (!options.method.empty()) args.push_back((zip ? L"-mm=" : L"-m0=") + options.method);
    if (options.dictionary_mib) args.push_back(L"-md=" + std::to_wstring(options.dictionary_mib) + L"m");
    if (options.word_size) args.push_back(L"-mfb=" + std::to_wstring(options.word_size));
    if (options.threads) args.push_back(L"-mmt=" + std::to_wstring(options.threads));
    if (options.memory_limit_percent) args.push_back(L"-mmemuse=p" + std::to_wstring(options.memory_limit_percent));
    if (!zip && options.disable_solid) args.push_back(L"-ms=off");
    else if (!zip && options.solid_bytes) args.push_back(L"-ms=" + std::to_wstring(options.solid_bytes) + L"b");
    if (options.volume_bytes) args.push_back(L"-v" + std::to_wstring(options.volume_bytes) + L"b");
    if (!options.password.empty()) {
        args.push_back(L"-p");
        if (zip) args.push_back(options.zip_legacy_encryption ? L"-mem=ZipCrypto" : L"-mem=AES256");
        else if (options.encrypt_names) args.push_back(L"-mhe=on");
    }
    return args;
}

ArchiveWriteResult Publish(const fs::path& staged, const fs::path& destination, bool split, bool unique,
    const std::atomic_bool* cancel) {
    if (Cancelled(cancel)) return WriteError(cancel);
    if (split) {
        std::vector<std::pair<fs::path, fs::path>> parts;
        for (const auto& file : fs::directory_iterator(pulse::path::ParentDirectory(staged))) {
            if (file.path().stem() == staged.filename()) {
                const fs::path target = destination.wstring() + file.path().extension().wstring();
                if (fs::exists(target)) return WriteError(cancel, WinError(ERROR_FILE_EXISTS, target));
                parts.emplace_back(file.path(), target);
            }
        }
        // Publish the head last so readers reaching .001 can open the whole set.
        std::ranges::sort(parts, std::greater{}, &std::pair<fs::path, fs::path>::first);
        const auto head = destination.wstring() + L".001";
        if (parts.empty() || parts.back().second != fs::path(head)) return WriteError(cancel);
        size_t moved = 0;
        for (const auto& [source, target] : parts) {
            if (!MoveFileExW(source.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH)) {
                auto error = WinError(GetLastError(), target);
                while (moved) {
                    const auto& [rollback_source, rollback_target] = parts[--moved];
                    if (!MoveFileExW(rollback_target.c_str(), rollback_source.c_str(), MOVEFILE_WRITE_THROUGH))
                        error += L"\n" + WinError(GetLastError(), rollback_target);
                }
                return WriteError(cancel, std::move(error));
            }
            ++moved;
        }
        return {{ArchiveOutcome::Success, 0, ArchivePasswordState::Unknown, {}}, head};
    }
    auto target = destination;
    for (unsigned index = 2;; ++index) {
        if (MoveFileExW(staged.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH))
            return {{ArchiveOutcome::Success, 0, ArchivePasswordState::Unknown, {}}, target.wstring()};
        const auto error = GetLastError();
        if (!unique || index >= 10000 ||
            (error != ERROR_ALREADY_EXISTS && error != ERROR_FILE_EXISTS &&
                (error != ERROR_ACCESS_DENIED || !fs::exists(target))))
            return WriteError(cancel, WinError(error, target));
        if (Cancelled(cancel)) return WriteError(cancel);
        target = pulse::path::ParentDirectory(destination) / NumberedName(destination.filename(), index);
    }
}
} // namespace

bool IsWritableArchivePath(const std::wstring& path) {
    const auto extension = fs::path(path).extension().wstring();
    return Equal(extension, L".zip") || Equal(extension, L".7z");
}

ArchiveOperationResult TestArchive(const std::wstring& path, const std::wstring& password,
    const std::atomic_bool* cancel, const ArchiveProgressCallback& progress) {
    if (password.size() > 256 || password.find_first_of(L"\r\n") != password.npos ||
        password.find(L'\0') != password.npos)
        return WriteError(cancel, l10n::Get(l10n::StringId::ArchiveInputFailed));
    auto run = RunArchiveTool({L"t", L"-y", L"--", path}, cancel, progress, {}, password);
    const bool prompted = run.output.find(L"Enter password") != std::wstring::npos;
    auto result = Result(std::move(run));
    if (prompted) result.password_state = ArchivePasswordState::Required;
    return result;
}

FileChecksumResult CalculateFileChecksums(const std::vector<std::wstring>& paths, FileChecksum algorithm,
    const std::atomic_bool* cancel, const ArchiveProgressCallback& progress) {
    FileChecksumResult result;
    for (const auto& path : paths) {
        const DWORD attrs = GetFileAttributesW(path.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY)) {
            result.error = WinError(attrs == INVALID_FILE_ATTRIBUTES ? GetLastError() : ERROR_DIRECTORY, path);
            return result;
        }
        if (progress) {
            ArchiveProgress status;
            status.phase = ArchivePhase::Extracting;
            status.current_item = path;
            status.percent = static_cast<int>(100 * result.values.size() / paths.size());
            progress(status);
        }
        auto run = RunArchiveTool({L"h", algorithm == FileChecksum::Sha256 ? L"-scrcSHA256" : L"-scrcCRC32",
            L"-slfh", L"-ba", L"-bd", L"-spd", L"--", path}, cancel, {});
        if (run.outcome != ArchiveOutcome::Success) {
            static_cast<ArchiveOperationResult&>(result) = Result(std::move(run));
            return result;
        }
        const auto first = run.output.find_first_not_of(L" \t\r\n");
        const auto end = run.output.find_last_not_of(L" \t\r\n");
        const auto digest = first == run.output.npos ? L"" : run.output.substr(first, end - first + 1);
        if (digest.size() != (algorithm == FileChecksum::Sha256 ? 64u : 8u) ||
            digest.find_first_not_of(L"0123456789abcdefABCDEF") != digest.npos) {
            result.error = l10n::Get(l10n::StringId::OperationHashInitializeFailed);
            return result;
        }
        result.values.push_back(digest);
    }
    result.outcome = Cancelled(cancel) ? ArchiveOutcome::Cancelled : ArchiveOutcome::Success;
    return result;
}

ArchiveWriteResult CreateArchive(const std::wstring& path, const std::vector<std::wstring>& sources,
    const ArchiveCompressionOptions& options, bool choose_unique_name, const std::atomic_bool* cancel,
    const ArchiveProgressCallback& progress) {
    try {
        if (Cancelled(cancel) || sources.empty() || !ValidOptions(options)) return WriteError(cancel);
        const auto destination = fs::absolute(path).lexically_normal();
        const auto parent = pulse::path::ParentDirectory(destination);
        const auto expected_extension = options.format == ArchiveFormat::Zip ? L".zip" : L".7z";
        if (!Equal(destination.extension().wstring(), expected_extension) ||
            !IsSafeArchiveMember(destination.filename().wstring())) return WriteError(cancel);
        std::vector<fs::path> inputs;
        for (const auto& source : sources) {
            const auto input = fs::absolute(source).lexically_normal();
            if (InTree(parent.generic_wstring(), input.generic_wstring()))
                return WriteError(cancel, Pick(L"请将压缩包保存到所选文件夹之外。", L"Save the archive outside the selected folder."));
            inputs.push_back(input);
        }
        Stage stage;
        if (!stage.Create(parent)) return WriteError(cancel, WinError(GetLastError(), parent));
        const bool common_parent = std::ranges::all_of(inputs, [&](const auto& input) {
            return Equal(pulse::path::ParentDirectory(input).wstring(), pulse::path::ParentDirectory(inputs.front()).wstring());
        });
        const auto input_dir = common_parent ? pulse::path::ParentDirectory(inputs.front()) : stage.path / L"input";
        if (!common_parent) fs::create_directory(input_dir);
        std::vector<std::wstring> names;
        std::wstring error;
        uint64_t input_bytes = 0;
        for (const auto& source : inputs) {
            const auto name = source.filename().wstring();
            if (std::ranges::any_of(names, [&](const auto& existing) { return Equal(existing, name); }))
                return WriteError(cancel, Pick(L"所选项目包含同名文件或文件夹。\n",
                    L"The selection contains duplicate names.\n") + name);
            if (!PrepareInput(source, common_parent ? fs::path{} : input_dir / name, cancel, error, progress ? &input_bytes : nullptr))
                return WriteError(cancel, std::move(error));
            names.push_back(name);
        }
        const auto list = stage.path / L"inputs.txt";
        if (!WriteList(list, names)) return WriteError(cancel, WinError(ERROR_WRITE_FAULT, list));
        const auto staged = stage.path / (std::wstring(L"archive") + expected_extension);
        auto args = CompressionArguments(options);
        args.insert(args.end(), {L"-i@" + list.wstring(), L"--", staged.wstring()});
        auto created = Result(RunArchiveTool(std::move(args), cancel, progress,
            path::StripExtendedPathPrefix(input_dir.wstring()), options.password, input_bytes));
        if (created.outcome != ArchiveOutcome::Success) return {std::move(created), {}};
        auto tested = TestArchive(staged.wstring() + (options.volume_bytes ? L".001" : L""),
            options.password, cancel);
        if (tested.outcome != ArchiveOutcome::Success) return {std::move(tested), {}};
        return Publish(staged, destination, options.volume_bytes != 0, choose_unique_name, cancel);
    } catch (const fs::filesystem_error& error) {
        return WriteError(cancel, WinError(error.code().value(), error.path1()));
    }
}

ArchiveWriteResult EditArchive(const std::wstring& path, const std::wstring& prefix,
    const std::vector<ArchiveInput>& additions, const std::vector<std::wstring>& deletions,
    const std::atomic_bool* cancel, const ArchiveProgressCallback& progress,
    const std::optional<ArchiveFileVersion>& expected) {
    if (Cancelled(cancel) || !IsWritableArchivePath(path) ||
        (!prefix.empty() && (!prefix.ends_with(L'/') || !IsSafeArchiveMember(prefix))))
        return WriteError(cancel);
    try {
        static std::mutex edit_mutex;
        const std::unique_lock edit_lock(edit_mutex, std::try_to_lock);
        if (!edit_lock.owns_lock()) return WriteError(cancel, l10n::Get(l10n::StringId::ArchiveReadLocked));
        const auto original = fs::absolute(path).lexically_normal();
        BY_HANDLE_FILE_INFORMATION original_info{};
        auto locked = ReadLocked(original, original_info);
        if (!locked) return WriteError(cancel, WinError(GetLastError(), original));
        const auto version = ArchiveVersion(original_info);
        if (expected && *expected != version)
            return WriteError(cancel, Pick(L"压缩包已被修改。请刷新后重试。", L"The archive has changed. Refresh it and try again."));
        const auto listing = ListArchive(original.wstring(), {}, cancel);
        if (listing.outcome != ArchiveOutcome::Success) return {listing, {}};
        if (listing.password_state != ArchivePasswordState::NotRequired)
            return WriteError(cancel, Pick(L"此加密压缩包只能读取。", L"This encrypted archive is read-only."));
        Stage stage;
        const auto parent = pulse::path::ParentDirectory(original);
        if (!stage.Create(parent)) return WriteError(cancel, WinError(GetLastError(), parent));
        const auto staged = stage.path / original.filename();
        const auto input_dir = stage.path / L"input";
        std::vector<std::wstring> members;
        std::set<std::wstring> delete_names;
        for (const auto& name : deletions) {
            if (!name.starts_with(prefix) || !IsSafeArchiveMember(name)) return WriteError(cancel);
            const bool directory = name.ends_with(L'/');
            for (const auto& entry : listing.entries)
                if (entry.path == name || (directory && entry.path.starts_with(name)))
                    delete_names.insert(entry.path);
        }
        if (!deletions.empty() && delete_names.empty())
            return WriteError(cancel, l10n::Get(l10n::StringId::ArchiveSelectionMissing));
        for (const auto& addition : additions) {
            const auto source = fs::absolute(addition.path).lexically_normal();
            if (Equal(source.wstring(), original.wstring()) ||
                InTree(stage.path.generic_wstring(), source.generic_wstring()))
                return WriteError(cancel, Pick(L"不能将压缩包添加到自身。", L"An archive cannot contain itself."));
            auto member = prefix + source.filename().wstring();
            const auto occupied = [&](std::wstring_view candidate) {
                return std::ranges::any_of(listing.entries, [&](const auto& entry) {
                    return InTree(entry.path, candidate);
                });
            };
            const auto queued = [&](std::wstring_view candidate) {
                return std::ranges::any_of(members, [&](const auto& existing) { return Equal(candidate, existing); });
            };
            if (occupied(member)) {
                if (!addition.collision)
                    return WriteError(cancel, Pick(L"包内出现了新的同名项目。请刷新后重试。", L"A new name conflict appeared. Refresh the archive and try again."));
                if (*addition.collision == ArchiveCollision::Skip) continue;
                if (*addition.collision == ArchiveCollision::Replace) {
                    // The prompt covers one immediate child, including an implicit
                    // folder. Never extend that authority to a case variant.
                    std::wstring_view root;
                    for (const auto& entry : listing.entries) {
                        if (!InTree(entry.path, member)) continue;
                        const std::wstring_view child(entry.path.data(),
                            member.size() + (entry.path.size() > member.size() ? 1 : 0));
                        if (!child.starts_with(prefix) || (!root.empty() && root != child) ||
                            !delete_names.insert(entry.path).second)
                            return WriteError(cancel, Pick(
                                L"无法唯一确定要替换的包内项目。请检查重名项和路径大小写，或将新项目改名后再添加。\n",
                                L"Cannot identify a single archive item to replace. Check duplicate names and path casing, or rename the new item.\n") +
                                member);
                        root = child;
                    }
                } else {
                    for (unsigned suffix = 2; occupied(member) || queued(member); ++suffix)
                        member = prefix + NumberedName(source.filename(), suffix);
                }
            }
            if (queued(member))
                return WriteError(cancel, Pick(L"所选项目包含同名文件或文件夹。", L"The selection contains duplicate names."));
            if (!IsSafeArchiveMember(member)) return WriteError(cancel);
            const auto target = ArchiveMemberPath(input_dir, member);
            fs::create_directories(pulse::path::ParentDirectory(target));
            std::wstring error;
            if (!PrepareInput(source, target, cancel, error)) return WriteError(cancel, std::move(error));
            members.push_back(std::move(member));
        }
        if (members.empty() && delete_names.empty())
            return {{ArchiveOutcome::Success, 0, ArchivePasswordState::NotRequired, {}}, original.wstring()};
        if (!CopyInputFile(original, staged, cancel)) return WriteError(cancel, WinError(GetLastError(), original));
        const auto edit = [&](std::wstring command, const std::vector<std::wstring>& names, const std::wstring& cwd) {
            const auto list = stage.path / (command + L".txt");
            if (!WriteList(list, names)) return static_cast<ArchiveOperationResult>(WriteError(cancel, WinError(ERROR_WRITE_FAULT, list)));
            return Result(RunArchiveTool({command, L"-spd", L"-ssc", L"-scsUTF-8", L"-y",
                L"-i@" + list.wstring(), L"--", staged.wstring()}, cancel, progress, cwd));
        };
        if (!delete_names.empty()) {
            auto deleted = edit(L"d", {delete_names.begin(), delete_names.end()}, {});
            if (deleted.outcome != ArchiveOutcome::Success) return {std::move(deleted), {}};
        }
        if (!members.empty()) {
            auto added = edit(L"a", members, path::StripExtendedPathPrefix(input_dir.wstring()));
            if (added.outcome != ArchiveOutcome::Success) return {std::move(added), {}};
        }
        auto tested = TestArchive(staged.wstring(), {}, cancel);
        if (tested.outcome != ArchiveOutcome::Success) return {std::move(tested), {}};
        const auto updated = ListArchive(staged.wstring(), {}, cancel);
        if (updated.outcome != ArchiveOutcome::Success) return {updated, {}};
        const auto backup_dir = stage.path / L"original";
        fs::create_directory(backup_dir);
        const auto backup = (backup_dir / original.filename()).wstring();
        if (Cancelled(cancel)) return WriteError(cancel);

        // Reopen with rename access and verify the file while writes and renames are excluded.
        locked.reset();
        BY_HANDLE_FILE_INFORMATION current_info{};
        auto current = ReadLocked(original, current_info, DELETE);
        if (!current || ArchiveVersion(current_info) != version)
            return WriteError(cancel, l10n::Get(l10n::StringId::ArchiveReadLocked));
        if (Cancelled(cancel)) return WriteError(cancel);
        if (!DestinationGuard::RenameHandle(current.get(), backup))
            return WriteError(nullptr, WinError(GetLastError(), original));
        stage.keep = true;
        if (!MoveFileExW(staged.c_str(), original.c_str(), MOVEFILE_WRITE_THROUGH)) {
            const DWORD publish_error = GetLastError();
            if (DestinationGuard::RenameHandle(current.get(), original.wstring())) {
                stage.keep = false;
                return WriteError(nullptr, WinError(publish_error, original));
            }
            // A new file at the original path must survive rollback as well.
            return WriteError(nullptr, WinError(publish_error, original) + L"\n" +
                Pick(L"原压缩包已保留", L"The original archive was kept") + L"\n" + backup);
        }
        stage.keep = false;
        return {{ArchiveOutcome::Success, 0, ArchivePasswordState::NotRequired, {}}, original.wstring()};
    } catch (const fs::filesystem_error& error) {
        return WriteError(cancel, WinError(error.code().value(), error.path1()));
    }
}
} // namespace pulse::ops

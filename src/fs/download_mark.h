// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.

#pragma once

#include "../common/file_identity.h"
#include <memory>
#include <optional>
#include <string_view>

namespace pulse::fs {

struct DownloadMark {
    FileIdentity identity;
    LONGLONG change_time = 0;
    LONGLONG write_time = 0;
};

namespace download_mark {

inline auto Open(const std::wstring& path, DWORD access, DWORD share) {
    const std::wstring stream_path = path + L":Zone.Identifier:$DATA";
    const HANDLE handle = CreateFileW(stream_path.c_str(), access, share, nullptr, OPEN_EXISTING,
                                      FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    return std::unique_ptr<void, decltype(&CloseHandle)>(
        handle == INVALID_HANDLE_VALUE ? nullptr : handle, CloseHandle);
}

inline std::string_view Trim(std::string_view value) {
    const size_t start = value.find_first_not_of(" \t\r");
    if (start == std::string_view::npos) return {};
    return value.substr(start, value.find_last_not_of(" \t\r") - start + 1);
}

inline bool IsInternetZone(HANDLE stream) {
    char buffer[4096]{};
    DWORD read = 0;
    if (!ReadFile(stream, buffer, sizeof(buffer), &read, nullptr)) return false;
    const std::string_view bytes(buffer, read);
    const bool little_endian = bytes.starts_with("\xFF\xFE");
    const bool big_endian = bytes.starts_with("\xFE\xFF");
    if (little_endian || big_endian) {
        DWORD written = 0;
        for (DWORD index = 2; index + 1 < read; index += 2) {
            const DWORD low = index + (big_endian ? 1u : 0u);
            const DWORD high = index + (little_endian ? 1u : 0u);
            // INI keywords and zone IDs are ASCII. Keep non-ASCII cells from
            // accidentally matching the keywords after narrowing.
            buffer[written++] = buffer[high] == 0 ? buffer[low] : '?';
        }
        read = written;
    }
    for (DWORD index = 0; index < read; ++index) {
        char& ch = buffer[index];
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
    }
    std::string_view lines(buffer, read);
    if (lines.starts_with("\xEF\xBB\xBF")) lines.remove_prefix(3);
    bool zone_section = false;
    while (!lines.empty()) {
        const size_t end = lines.find('\n');
        const auto line = Trim(lines.substr(0, end));
        if (line.starts_with('[')) zone_section = line == "[zonetransfer]";
        const size_t equals = line.find('=');
        if (zone_section && equals != std::string_view::npos &&
            Trim(line.substr(0, equals)) == "zoneid") {
            const auto zone = Trim(line.substr(equals + 1));
            return zone == "3" || zone == "4";
        }
        if (end == std::string_view::npos) break;
        lines.remove_prefix(end + 1);
    }
    return false;
}

inline DownloadMark Snapshot(HANDLE stream) {
    DownloadMark mark;
    FILE_BASIC_INFO info{};
    if (ReadFileIdentity(stream, mark.identity) &&
        GetFileInformationByHandleEx(stream, FileBasicInfo, &info, sizeof(info)) &&
        !(info.FileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
        mark.change_time = info.ChangeTime.QuadPart;
        mark.write_time = info.LastWriteTime.QuadPart;
        return mark;
    }
    return {};
}

} // namespace download_mark

inline std::optional<DownloadMark> ReadDownloadMark(const std::wstring& path) {
    const auto stream = download_mark::Open(path, GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE);
    if (!stream || !download_mark::IsInternetZone(stream.get())) return std::nullopt;
    return download_mark::Snapshot(stream.get());
}

inline bool UnblockDownload(const std::wstring& path, const DownloadMark& expected) {
    if (!expected.identity.Valid()) return false;
    const auto stream = download_mark::Open(path, GENERIC_READ | DELETE, FILE_SHARE_READ);
    if (!stream || !download_mark::IsInternetZone(stream.get())) return false;
    const auto actual = download_mark::Snapshot(stream.get());
    if (!(actual.identity == expected.identity) || actual.change_time != expected.change_time ||
        actual.write_time != expected.write_time) return false;
    // Delete through the verified stream handle so a replaced path cannot be unblocked.
    FILE_DISPOSITION_INFO remove{TRUE};
    return SetFileInformationByHandle(stream.get(), FileDispositionInfo, &remove, sizeof(remove)) != FALSE;
}

} // namespace pulse::fs

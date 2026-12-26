// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "text_decode.h"
#include "content_file.h"
#include "text_extensions.h"
#include "../fs/cloud_state.h"

#include <algorithm>
#include <cwctype>
#include <iterator>

namespace pulse::text {

bool IsOfflinePlaceholder(DWORD attributes) noexcept {
    return fs::IsCloudPlaceholder(attributes);
}

bool IsKnownTextExtension(std::wstring_view extension) noexcept {
    return std::find(std::begin(kKnownTextExtensions), std::end(kKnownTextExtensions), extension) !=
        std::end(kKnownTextExtensions);
}

bool LooksBinary(const std::vector<uint8_t>& bytes) noexcept {
    if (bytes.size() >= 2 && ((bytes[0] == 0xFF && bytes[1] == 0xFE) ||
                             (bytes[0] == 0xFE && bytes[1] == 0xFF))) return false;
    size_t controls = 0;
    const size_t sample = (std::min)(bytes.size(), static_cast<size_t>(64 * 1024));
    for (size_t i = 0; i < sample; ++i) {
        const uint8_t c = bytes[i];
        if (c == 0) return true;
        if (c < 0x09 || (c > 0x0D && c < 0x20)) ++controls;
    }
    return controls * 20 > sample;
}

bool Decode(const std::vector<uint8_t>& bytes, std::wstring& output, Encoding encoding) {
    output.clear();
    size_t offset = 0;
    if (bytes.size() >= 2 && bytes[0] == 0xFF && bytes[1] == 0xFE) {
        if (bytes.size() % 2) return false;
        offset = 2;
        output.reserve((bytes.size() - offset) / 2);
        for (size_t i = offset; i < bytes.size(); i += 2)
            output.push_back(static_cast<wchar_t>(bytes[i] | (bytes[i + 1] << 8)));
        return true;
    }
    if (bytes.size() >= 2 && bytes[0] == 0xFE && bytes[1] == 0xFF) {
        if (bytes.size() % 2) return false;
        offset = 2;
        output.reserve((bytes.size() - offset) / 2);
        for (size_t i = offset; i < bytes.size(); i += 2)
            output.push_back(static_cast<wchar_t>((bytes[i] << 8) | bytes[i + 1]));
        return true;
    }
    if (bytes.size() >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF)
        offset = 3;
    if (offset == bytes.size()) return true;
    const char* raw = reinterpret_cast<const char*>(bytes.data() + offset);
    const int raw_size = static_cast<int>(bytes.size() - offset);
    UINT code_page = offset == 3 ? CP_UTF8 : encoding == Encoding::System ? CP_ACP : encoding == Encoding::Gb18030 ? 54936 : CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    int chars = MultiByteToWideChar(code_page, flags, raw, raw_size, nullptr, 0);
    if (chars <= 0 && encoding == Encoding::Auto && offset == 0) {
        code_page = CP_ACP;
        flags = 0;
        chars = MultiByteToWideChar(code_page, flags, raw, raw_size, nullptr, 0);
    }
    if (chars <= 0) return false;
    output.resize(chars);
    return MultiByteToWideChar(code_page, flags, raw, raw_size, output.data(), chars) == chars;
}

static bool ReadTextFile(const std::wstring& path, uint64_t maximum_bytes, std::wstring& output,
                         uint64_t& bytes_read, DWORD* error, Encoding encoding, bool local_only) {
    output.clear();
    bytes_read = 0;
    constexpr DWORD sharing = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    BY_HANDLE_FILE_INFORMATION before{};
    HANDLE file = local_only ? OpenLocalContentFile(path.c_str(), sharing, before)
        : CreateFileW(path.c_str(), GENERIC_READ, sharing, nullptr, OPEN_EXISTING,
                      FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        if (error) *error = GetLastError();
        return false;
    }
    if (!local_only && !GetFileInformationByHandle(file, &before)) {
        if (error) *error = GetLastError();
        CloseHandle(file); return false;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 ||
        static_cast<uint64_t>(size.QuadPart) > maximum_bytes) {
        if (error) *error = size.QuadPart > 0 ? ERROR_FILE_TOO_LARGE : GetLastError();
        CloseHandle(file);
        return false;
    }
    std::vector<uint8_t> bytes(static_cast<size_t>(size.QuadPart));
    size_t done = 0;
    while (done < bytes.size()) {
        DWORD read = 0;
        const DWORD chunk = static_cast<DWORD>((std::min)(bytes.size() - done,
                                                          static_cast<size_t>(UINT32_MAX)));
        if (!::ReadFile(file, bytes.data() + done, chunk, &read, nullptr) || read == 0) {
            if (error) *error = GetLastError();
            CloseHandle(file);
            return false;
        }
        done += read;
    }
    BY_HANDLE_FILE_INFORMATION after{}, current{};
    bool stable = GetFileInformationByHandle(file, &after) &&
        before.nFileSizeHigh == after.nFileSizeHigh && before.nFileSizeLow == after.nFileSizeLow &&
        CompareFileTime(&before.ftLastWriteTime, &after.ftLastWriteTime) == 0;
    HANDLE path_file = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | (local_only ? FILE_FLAG_OPEN_NO_RECALL : 0), nullptr);
    stable = stable && path_file != INVALID_HANDLE_VALUE && GetFileInformationByHandle(path_file, &current) &&
        current.nFileIndexHigh == before.nFileIndexHigh && current.nFileIndexLow == before.nFileIndexLow &&
        current.dwVolumeSerialNumber == before.dwVolumeSerialNumber;
    if (path_file != INVALID_HANDLE_VALUE) CloseHandle(path_file);
    CloseHandle(file);
    if (!stable) { if (error) *error = ERROR_RETRY; return false; }
    bytes_read = done;
    if (LooksBinary(bytes)) {
        if (error) *error = ERROR_BAD_FORMAT;
        return false;
    }
    const bool decoded = Decode(bytes, output, encoding);
    if (!decoded && error) *error = ERROR_BAD_FORMAT;
    return decoded;
}

bool ReadFile(const std::wstring& path, uint64_t maximum_bytes, std::wstring& output,
              uint64_t& bytes_read, DWORD* error, Encoding encoding) {
    return ReadTextFile(path, maximum_bytes, output, bytes_read, error, encoding, false);
}

bool ReadLocalTextFile(const std::wstring& path, uint64_t maximum_bytes, std::wstring& output,
                       uint64_t& bytes_read, DWORD* error, Encoding encoding) {
    return ReadTextFile(path, maximum_bytes, output, bytes_read, error, encoding, true);
}

} // namespace pulse::text

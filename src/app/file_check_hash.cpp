// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "file_check_hash.h"
#include "../common/path_utils.h"
#include "../common/unique_resource.h"
#include "../common/utf8_file.h"
#include <bcrypt.h>
#include <filesystem>

namespace pulse {
namespace {

struct CloseFile { void operator()(HANDLE file) const noexcept { CloseHandle(file); } };
struct CloseHash { void operator()(BCRYPT_HASH_HANDLE hash) const noexcept { BCryptDestroyHash(hash); } };
using File = UniqueResource<HANDLE, nullptr, CloseFile>;
using Hash = UniqueResource<BCRYPT_HASH_HANDLE, nullptr, CloseHash>;

struct Algorithm {
    const wchar_t* name;
    BCRYPT_ALG_HANDLE provider;
    DWORD bytes;
};

const Algorithm algorithms[] = {
    {L"MD5", BCRYPT_MD5_ALG_HANDLE, 16},
    {L"SHA1", BCRYPT_SHA1_ALG_HANDLE, 20},
    {L"SHA256", BCRYPT_SHA256_ALG_HANDLE, 32},
    {L"SHA384", BCRYPT_SHA384_ALG_HANDLE, 48},
    {L"SHA512", BCRYPT_SHA512_ALG_HANDLE, 64},
};
constexpr size_t unknown = std::size(algorithms);

std::wstring_view Leaf(std::wstring_view path) {
    return path.substr(path.find_last_of(L"/\\") + 1);
}

std::wstring_view Trim(std::wstring_view text) {
    constexpr auto spaces = L" \t\r\n";
    const auto start = text.find_first_not_of(spaces);
    if (start == text.npos) return {};
    return text.substr(start, text.find_last_not_of(spaces) - start + 1);
}

size_t AlgorithmIndex(std::wstring_view label) {
    if (label.size() > 7) return unknown;
    std::wstring name(label);
    if (name.size() > 3 && name[3] == L'-') name.erase(3, 1);
    if (path::EqualInsensitive(name, L"sha265")) return 2;
    for (size_t i = 0; i < unknown; ++i) {
        if (path::EqualInsensitive(name, algorithms[i].name)) return i;
    }
    return unknown;
}

size_t DigestIndex(std::wstring_view value) {
    for (size_t i = 0; i < unknown; ++i) {
        if (value.size() == algorithms[i].bytes * 2 &&
            value.find_first_not_of(L"0123456789abcdefABCDEF") == value.npos) return i;
    }
    return unknown;
}

struct Entry {
    std::wstring_view name;
    std::wstring_view digest;
    size_t index = unknown;
};

Entry ParseEntry(std::wstring_view line) {
    const auto split = line.find_first_of(L" \t");
    const auto token = line.substr(0, split);
    const auto index = DigestIndex(token);
    if (index != unknown) {
        auto name = line.substr(token.size());
        if (name.starts_with(L"  ")) return {name.substr(2), token, index};
        name = Trim(name);
        if (name == L"*") return {};
        if (name.starts_with(L'*')) name.remove_prefix(1);
        return {name, token, index};
    }
    const auto open = line.find(L'(');
    const auto close = line.rfind(L')');
    if (open == line.npos || close == line.npos || close <= open + 1) return {};
    const auto tail = Trim(line.substr(close + 1));
    if (!tail.starts_with(L'=')) return {};
    const auto value = Trim(tail.substr(1));
    const auto algorithm = AlgorithmIndex(Trim(line.substr(0, open)));
    if (algorithm != DigestIndex(value)) return {};
    return {line.substr(open + 1, close - open - 1), value, algorithm};
}

bool MatchesFile(std::wstring_view name, std::wstring_view file, std::wstring_view manifest) {
    if (name.find(L'\0') != name.npos || !path::EqualInsensitive(Leaf(name), Leaf(file))) return false;
    if (name.find_first_of(L"/\\") == name.npos) return true;
    namespace fs = std::filesystem;
    const auto entry = fs::path(manifest).parent_path() / fs::path(name);
    std::error_code ec;
    const auto expected = fs::absolute(entry, ec).lexically_normal();
    if (ec) return false;
    const auto selected = fs::absolute(fs::path(file), ec).lexically_normal();
    return !ec && path::EqualInsensitive(expected.native(), selected.native());
}

Entry FindEntry(std::wstring_view text, std::wstring_view file, std::wstring_view manifest,
                const std::atomic_bool& cancel) {
    const auto suffix = AlgorithmIndex(manifest.substr(manifest.rfind(L'.') + 1));
    Entry found;
    Entry bare;
    size_t lines = 0;
    while (!text.empty() && !cancel.load()) {
        const auto end = text.find(L'\n');
        const auto line = Trim(text.substr(0, end));
        text.remove_prefix(end == text.npos ? text.size() : end + 1);
        if (line.empty() || line.starts_with(L'#') || line.starts_with(L';')) continue;
        ++lines;
        const auto entry = ParseEntry(line);
        if (entry.index == unknown || (suffix != unknown && suffix != entry.index)) continue;
        if (entry.name.empty()) {
            bare = entry;
            continue;
        }
        if (!MatchesFile(entry.name, file, manifest)) continue;
        if (found.index != unknown && !path::EqualInsensitive(found.digest, entry.digest)) return {};
        found = entry;
    }
    return lines == 1 && bare.index != unknown ? bare : found;
}

} // namespace

FileCheckHashes RunFileCheckHash(const std::wstring& file, const std::wstring& manifest,
                                 bool english, const std::atomic_bool& cancel, int algorithm) {
    const auto fail = [](std::wstring message) { return FileCheckHashes{{}, std::move(message), false}; };
    const auto canceled = english ? L"Canceled." : L"已取消。";
    const auto failed = english ? L"Could not calculate the hash." : L"无法计算哈希值。";
    if (cancel.load()) return fail(canceled);
    std::wstring text;
    Entry expected;
    if (algorithm >= static_cast<int>(unknown)) return fail(failed);
    const auto input_value = Trim(manifest);
    if (manifest.empty()) {
        if (algorithm >= 0) expected.index = static_cast<size_t>(algorithm);
    } else if (algorithm >= 0 && input_value.find_first_of(L"\\/:.") == std::wstring_view::npos) {
        const auto index = static_cast<size_t>(algorithm);
        if (DigestIndex(input_value) != index) {
            const auto digits = std::to_wstring(algorithms[index].bytes * 2);
            return fail(std::wstring(algorithms[index].name) +
                (english ? L" requires " + digits + L" hexadecimal digits." :
                           L" 需要 " + digits + L" 位十六进制哈希值。"));
        }
        expected = {{}, input_value, index};
    } else {
        const std::wstring path(input_value);
        if (!ReadUtf8File(path, text)) {
            return fail(english ? L"Could not read the checksum file." : L"无法读取校验文件。");
        }
        expected = FindEntry(text, file, path, cancel);
        if (cancel.load()) return fail(canceled);
        if (expected.index == unknown) {
            return fail(english ? L"No unambiguous checksum for this file." : L"未找到可唯一确定的文件校验值。");
        }
    }
    const auto raw = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                 FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (raw == INVALID_HANDLE_VALUE) return fail(english ? L"Could not open the file." : L"无法打开文件。");
    File input(raw);
    std::array<Hash, unknown> hashes;
    for (size_t i = 0; i < hashes.size(); ++i) {
        if (expected.index != unknown && expected.index != i) continue;
        BCRYPT_HASH_HANDLE hash = nullptr;
        if (BCryptCreateHash(algorithms[i].provider, &hash, nullptr, 0, nullptr, 0, 0) < 0) return fail(failed);
        hashes[i].reset(hash);
    }
    std::vector<UCHAR> buffer(1024 * 1024);
    for (;;) {
        if (cancel.load()) return fail(canceled);
        DWORD count = 0;
        if (!ReadFile(input.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &count, nullptr)) {
            return fail(english ? L"Could not read the file." : L"无法读取文件。");
        }
        if (!count) break;
        for (const auto& hash : hashes) {
            if (cancel.load()) return fail(canceled);
            if (hash.get() && BCryptHashData(hash.get(), buffer.data(), count, 0) < 0) return fail(failed);
        }
    }

    FileCheckHashes result;
    constexpr auto hex = L"0123456789abcdef";
    for (size_t i = 0; i < hashes.size(); ++i) {
        if (!hashes[i].get()) continue;
        UCHAR bytes[64];
        const auto length = algorithms[i].bytes;
        if (BCryptFinishHash(hashes[i].get(), bytes, length, 0) < 0) return fail(failed);
        for (DWORD j = 0; j < length; ++j) {
            result.values[i] += hex[bytes[j] >> 4];
            result.values[i] += hex[bytes[j] & 15];
        }
    }
    if (cancel.load()) return fail(canceled);
    if (manifest.empty()) {
        result.ok = true;
        result.message = english ? L"Hashes calculated." : L"哈希值计算完成。";
    } else {
        result.ok = path::EqualInsensitive(result.values[expected.index], expected.digest);
        result.message = algorithms[expected.index].name;
        result.message += result.ok ? (english ? L" checksum matches." : L" 校验通过。")
                                    : (english ? L" checksum mismatch." : L" 校验不通过。");
    }
    return result;
}

std::wstring SaveFileCheckHash(const std::wstring& file, const std::wstring& output,
                               const std::wstring& value, bool english) {
    const auto failed = english ? L"Could not save the checksum." : L"无法保存校验值。";
    std::vector<uint8_t> bytes;
    if (DigestIndex(value) == unknown || !EncodeUtf8Bytes(value + L" *" + std::wstring(Leaf(file)) + L"\r\n", bytes)) {
        return failed;
    }
    const auto raw = CreateFileW(output.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
    if (raw == INVALID_HANDLE_VALUE) {
        if (GetLastError() == ERROR_FILE_EXISTS) return english ? L"File already exists." : L"文件已存在。";
        return failed;
    }
    File target(raw);
    DWORD written = 0;
    if (!WriteFile(raw, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) ||
        written != bytes.size() || !FlushFileBuffers(raw)) {
        FILE_DISPOSITION_INFO remove{TRUE};
        SetFileInformationByHandle(raw, FileDispositionInfo, &remove, sizeof(remove));
        return failed;
    }
    return english ? L"Checksum saved." : L"校验值已保存。";
}

} // namespace pulse

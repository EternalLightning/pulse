// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once
#include "../common/file_operation_error.h"
#include "../common/localization.h"
#include "../common/unique_resource.h"
#include "../fs/cloud_state.h"
#include <bcrypt.h>
#include <array>
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace pulse::ops {

inline HRESULT ComputeSha256(HANDLE file, const std::atomic<bool>& cancel, const std::atomic<bool>& pause,
                             std::array<uint8_t, 32>& digest, std::vector<uint8_t>& buffer) {
    if (cancel.load()) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
    struct CloseHash { void operator()(BCRYPT_HASH_HANDLE value) const noexcept { BCryptDestroyHash(value); } };
    BCRYPT_HASH_HANDLE hash = nullptr;
    const NTSTATUS created = BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &hash, nullptr, 0, nullptr, 0, 0);
    if (created < 0) return HRESULT_FROM_NT(created);
    UniqueResource<BCRYPT_HASH_HANDLE, nullptr, CloseHash> hash_owner(hash);
    if (buffer.empty()) buffer.resize(1024 * 1024);
    while (!cancel.load()) {
        while (pause.load() && !cancel.load()) Sleep(20);
        if (cancel.load()) break;
        DWORD read = 0;
        if (!ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr)) {
            const DWORD code = GetLastError();
            return HRESULT_FROM_WIN32(code);
        }
        if (read == 0) break;
        const NTSTATUS hashed = BCryptHashData(hash, buffer.data(), read, 0);
        if (hashed < 0) return HRESULT_FROM_NT(hashed);
    }
    if (cancel.load()) return HRESULT_FROM_WIN32(ERROR_CANCELLED);
    const NTSTATUS finished = BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0);
    if (finished < 0) return HRESULT_FROM_NT(finished);
    return cancel.load() ? HRESULT_FROM_WIN32(ERROR_CANCELLED) : S_OK;
}

inline bool Sha256Handle(HANDLE file, const std::wstring& path, const std::atomic<bool>& cancel,
                         const std::atomic<bool>& pause, std::array<uint8_t, 32>& digest,
                         std::wstring& error, std::vector<uint8_t>& buffer) {
    const auto result = ComputeSha256(file, cancel, pause, digest, buffer);
    if (FAILED(result) && !cancel.load() && error.empty())
        error = result == E_FAIL ? l10n::Get(l10n::StringId::OperationHashInitializeFailed)
                                 : format::FileOperationErrorText(result) + L" | " + path;
    return SUCCEEDED(result);
}

struct CloseVerificationFile { void operator()(HANDLE value) const noexcept { CloseHandle(value); } };
using VerificationFile = UniqueResource<HANDLE, nullptr, CloseVerificationFile>;

inline HRESULT OpenVerificationFile(const std::wstring& path, VerificationFile& file) {
    const auto raw = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (raw == INVALID_HANDLE_VALUE) return HRESULT_FROM_WIN32(GetLastError());
    file.reset(raw);
    FILE_BASIC_INFO info{};
    if (!GetFileInformationByHandleEx(raw, FileBasicInfo, &info, sizeof(info))) return HRESULT_FROM_WIN32(GetLastError());
    if (info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) return S_FALSE;
    if (info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
        FILE_ATTRIBUTE_TAG_INFO tag{};
        if (!GetFileInformationByHandleEx(raw, FileAttributeTagInfo, &tag, sizeof(tag))) return HRESULT_FROM_WIN32(GetLastError());
        if (!fs::IsCloudReparseTag(tag.ReparseTag)) return S_FALSE;
    }
    return S_OK;
}

// Hold both objects through comparison. Only a completed pair of unequal
// hashes is a checksum mismatch. IO failures retain their path and HRESULT.
inline HRESULT VerifyCopiedFile(const std::wstring& source, const std::wstring& destination,
                                const std::atomic<bool>& cancel, const std::atomic<bool>& pause,
                                std::vector<uint8_t>& buffer, std::wstring& failed_path) {
    VerificationFile input, output;
    failed_path = source;
    const HRESULT opened = OpenVerificationFile(source, input);
    if (FAILED(opened)) return opened;
    failed_path = destination;
    const HRESULT target = OpenVerificationFile(destination, output);
    if (FAILED(target)) return target;
    if (opened != target) return HRESULT_FROM_WIN32(ERROR_FILE_INVALID);
    if (opened == S_FALSE) { failed_path.clear(); return S_FALSE; }
    std::array<uint8_t, 32> a{}, b{};
    failed_path = source;
    const auto source_result = ComputeSha256(input.get(), cancel, pause, a, buffer);
    if (FAILED(source_result)) return source_result;
    failed_path = destination;
    const auto target_result = ComputeSha256(output.get(), cancel, pause, b, buffer);
    if (FAILED(target_result)) return target_result;
    if (a != b) return HRESULT_FROM_WIN32(ERROR_CRC);
    failed_path.clear();
    return S_OK;
}

} // namespace pulse::ops

// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "transfer_link.h"
#include "../common/path_parent.h"
#include "../ops/destination_guard.h"

namespace pulse::shell {

// Shell can overwrite a hard-linked file in place, changing every name.
// Move only the approved name aside and use fail-on-collision for its replacement.
class LinkReplacement {
public:
    HRESULT Begin(const std::wstring& destination, const FileIdentity& expected) {
        TransferLink::Handle probe(CreateFileW(destination.c_str(), 0,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
        if (probe.get() == INVALID_HANDLE_VALUE) return HRESULT_FROM_WIN32(GetLastError());
        BY_HANDLE_FILE_INFORMATION info{};
        if (!GetFileInformationByHandle(probe.get(), &info)) return HRESULT_FROM_WIN32(GetLastError());
        if (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return S_FALSE;
        if (info.nNumberOfLinks < 2) {
            if (!(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) return S_FALSE;
            FILE_ATTRIBUTE_TAG_INFO tag{};
            if (!GetFileInformationByHandleEx(probe.get(), FileAttributeTagInfo, &tag, sizeof(tag)))
                return HRESULT_FROM_WIN32(GetLastError());
            if (fs::IsCloudReparseTag(tag.ReparseTag)) return S_FALSE;
            if (tag.ReparseTag != IO_REPARSE_TAG_SYMLINK) return HRESULT_FROM_WIN32(ERROR_REPARSE_TAG_MISMATCH);
        }
        if (info.dwFileAttributes & FILE_ATTRIBUTE_READONLY) return HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED);
        TransferLink::Handle original(CreateFileW(destination.c_str(), DELETE | FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (original.get() == INVALID_HANDLE_VALUE) return HRESULT_FROM_WIN32(GetLastError());
        FileIdentity current;
        if (!ReadFileIdentity(original.get(), current) || current != expected)
            return HRESULT_FROM_WIN32(ERROR_FILE_INVALID);
        GUID nonce{};
        const HRESULT hr = CoCreateGuid(&nonce);
        if (FAILED(hr)) return hr;
        wchar_t suffix[40]{};
        StringFromGUID2(nonce, suffix, static_cast<int>(std::size(suffix)));
        original_path_ = destination;
        retained_path_ = (path::ParentDirectory(destination) / (L"pulse-replace-" + std::wstring(suffix + 1, 36) + L".tmp")).native();
        if (!ops::DestinationGuard::RenameHandle(original.get(), retained_path_)) return HRESULT_FROM_WIN32(GetLastError());
        retained_ = std::move(original);
        return S_OK;
    }

    HRESULT Finish(bool committed, std::wstring& failed_path) {
        if (!retained_) return S_OK;
        FILE_DISPOSITION_INFO remove{TRUE};
        const bool done = committed ?
            SetFileInformationByHandle(retained_.get(), FileDispositionInfo, &remove, sizeof(remove)) != FALSE :
            ops::DestinationGuard::RenameHandle(retained_.get(), original_path_);
        const DWORD code = done ? ERROR_SUCCESS : GetLastError();
        retained_.reset();
        if (!done) failed_path = retained_path_;
        return HRESULT_FROM_WIN32(code);
    }

    ~LinkReplacement() {
        if (retained_) ops::DestinationGuard::RenameHandle(retained_.get(), original_path_);
    }

private:
    TransferLink::Handle retained_;
    std::wstring original_path_, retained_path_;
};

} // namespace pulse::shell

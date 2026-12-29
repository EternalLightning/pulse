// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "../common/file_create.h"
#include "../common/file_identity.h"
#include "../fs/cloud_state.h"
#include <winioctl.h>
#include <memory>
#include <vector>

namespace pulse::shell {

// Shell copies the children of a top-level junction. Read the link itself,
// including a dangling or relative target, without opening the referred object.
struct TransferLink {
    struct Close {
        void operator()(HANDLE value) const { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    };
    using Handle = std::unique_ptr<void, Close>;
    std::vector<BYTE> data;
    bool directory = false;

    HRESULT Read(const std::wstring& path, const FileIdentity& expected = {}) {
        const DWORD attributes = GetFileAttributesW(path.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) return HRESULT_FROM_WIN32(GetLastError());
        if (!(attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return S_FALSE;
        Handle source(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
        if (source.get() == INVALID_HANDLE_VALUE) return HRESULT_FROM_WIN32(GetLastError());
        FILE_ATTRIBUTE_TAG_INFO info{};
        if (!GetFileInformationByHandleEx(source.get(), FileAttributeTagInfo, &info, sizeof(info)))
            return HRESULT_FROM_WIN32(GetLastError());
        if (fs::IsCloudReparseTag(info.ReparseTag)) return S_FALSE;
        if (info.ReparseTag != IO_REPARSE_TAG_SYMLINK && info.ReparseTag != IO_REPARSE_TAG_MOUNT_POINT)
            return HRESULT_FROM_WIN32(ERROR_REPARSE_TAG_MISMATCH);
        FileIdentity actual;
        if (expected.Valid() && (!ReadFileIdentity(source.get(), actual) || actual != expected))
            return HRESULT_FROM_WIN32(ERROR_FILE_INVALID);
        directory = (info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        data.resize(MAXIMUM_REPARSE_DATA_BUFFER_SIZE);
        DWORD count = 0;
        if (!DeviceIoControl(source.get(), FSCTL_GET_REPARSE_POINT, nullptr, 0,
                data.data(), static_cast<DWORD>(data.size()), &count, nullptr))
            return HRESULT_FROM_WIN32(GetLastError());
        if (count < 8 || std::memcmp(data.data(), &info.ReparseTag, sizeof(DWORD)))
            return HRESULT_FROM_WIN32(ERROR_INVALID_REPARSE_DATA);
        data.resize(count);
        return S_OK;
    }

    HRESULT Attach(HANDLE output) {
        DWORD ignored = 0;
        return DeviceIoControl(output, FSCTL_SET_REPARSE_POINT, data.data(),
            static_cast<DWORD>(data.size()), nullptr, 0, &ignored, nullptr) ?
            S_OK : HRESULT_FROM_WIN32(GetLastError());
    }

    HRESULT CopyTo(const std::wstring& path) {
        // Exclusive creation and handle-based rollback never modify a collision.
        Handle output(directory ? CreateDirectoryHandle(path, true) :
            CreateFileW(path.c_str(), GENERIC_WRITE | DELETE, FILE_SHARE_READ, nullptr, CREATE_NEW,
                FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (!output || output.get() == INVALID_HANDLE_VALUE) return HRESULT_FROM_WIN32(GetLastError());
        const HRESULT result = Attach(output.get());
        if (SUCCEEDED(result)) return result;
        FILE_DISPOSITION_INFO remove{TRUE};
        if (!SetFileInformationByHandle(output.get(), FileDispositionInfo, &remove, sizeof(remove)))
            return HRESULT_FROM_WIN32(GetLastError());
        return result;
    }
};

} // namespace pulse::shell

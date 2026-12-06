// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "open_with_dialog.h"
#include "../common/file_identity.h"
#include "../ops/clipboard.h"
#include <wrl/client.h>
#include <filesystem>
#include <memory>

namespace pulse::shell {

inline HRESULT OpenDeviceFileWith(IShellItemArray* items, const std::wstring& name) {
    struct LocalCopy {
        std::wstring directory;
        std::wstring path;
        FileIdentity identity;
        ~LocalCopy() {
            if (identity.Valid()) {
                const HANDLE file = CreateFileW(path.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE |
                    FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
                if (file != INVALID_HANDLE_VALUE) {
                    FileIdentity current;
                    if (ReadFileIdentity(file, current) && current == identity) {
                        FILE_DISPOSITION_INFO disposition{TRUE};
                        SetFileInformationByHandle(file, FileDispositionInfo, &disposition, sizeof(disposition));
                    }
                    CloseHandle(file);
                }
            }
            RemoveDirectoryW(directory.c_str());
        }
    };
    Microsoft::WRL::ComPtr<IDataObject> data;
    HRESULT hr = items->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&data));
    if (FAILED(hr)) return hr;

    std::error_code error;
    const auto temp = std::filesystem::temp_directory_path(error);
    if (error) return HRESULT_FROM_WIN32(error.value());
    GUID id{};
    hr = CoCreateGuid(&id);
    if (FAILED(hr)) return hr;
    wchar_t nonce[40]{};
    if (!StringFromGUID2(id, nonce, ARRAYSIZE(nonce))) return E_UNEXPECTED;
    auto copy = std::make_unique<LocalCopy>();
    const auto directory = (temp / (std::wstring(L"PulseDevice-") + nonce)).wstring();
    if (!CreateDirectoryW(directory.c_str(), nullptr)) return HRESULT_FROM_WIN32(GetLastError());
    copy->directory = directory;
    copy->path = (std::filesystem::path(directory) / name).wstring();
    hr = ops::PasteShellData(data.Get(), directory, DROPEFFECT_COPY);
    const DWORD attributes = GetFileAttributesW(copy->path.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES && !(attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)))
        ReadPathFileIdentity(copy->path, copy->identity);
    if (FAILED(hr)) return hr;
    if (!copy->identity.Valid()) return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);

    // A chosen app may open the staged copy after the system picker returns.
    thread_local std::vector<std::unique_ptr<LocalCopy>> opened;
    hr = ShowOpenWithDialog(copy->path);
    if (hr == S_OK) opened.push_back(std::move(copy));
    return hr;
}

} // namespace pulse::shell

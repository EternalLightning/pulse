// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "destination_guard.h"
#include "../common/path_parent.h"

namespace pulse::ops {

// Only acquire strict directory leases for paths containing a redirect. Ordinary
// network shares and virtual drives need not support file IDs for directory walks.
class TransferLinkDestinations {
public:
    bool Inspect(const std::wstring& directory) {
        if (!directories_.insert(directory).second) return true;
        for (auto part = std::filesystem::path(directory); !part.empty();) {
            const auto parent = path::ParentDirectory(part);
            if (parent == part) break;
            const auto attributes = GetFileAttributesW(part.c_str());
            if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                std::wstring error;
                if (!guard_.Capture(directory, error)) return false;
                linked_.insert(directory);
                break;
            }
            part = parent;
        }
        return true;
    }

    const DestinationLinkImpact* First() const {
        if (!guard_.Impacts().empty()) return &guard_.Impacts().front();
        return hard_link_.link_count ? &hard_link_ : nullptr;
    }

    bool InspectFile(const std::wstring& path, HANDLE handle, DWORD attributes) {
        if (attributes & FILE_ATTRIBUTE_REPARSE_POINT) {
            std::wstring error;
            if (!guard_.Capture(path, error)) return false;
            linked_.insert(path);
        }
        if (!handle || First()) return true;
        FILE_STANDARD_INFO info{};
        if (GetFileInformationByHandleEx(handle, FileStandardInfo, &info, sizeof(info)) &&
            !info.Directory && info.NumberOfLinks > 1)
            hard_link_ = {DestinationLinkKind::HardLink, path, {}, info.NumberOfLinks};
        return true;
    }

    bool ContainsDirectory(const FileIdentity& source) const {
        return First() && guard_.ContainsDirectory(source);
    }

    bool Pin(std::wstring& failed_path, bool moving) {
        std::wstring error;
        for (const auto& directory : linked_) {
            if (!guard_.PinDirectories(directory, error) || !guard_.Check(directory, error)) {
                failed_path = directory;
                return false;
            }
        }
        if (moving) {
            for (const auto& directory : linked_) {
                if (directories_.contains(directory) && !guard_.PinRenameDirectory(directory)) {
                    failed_path = directory;
                    return false;
                }
            }
        }
        return true;
    }

private:
    DestinationGuard guard_;
    DestinationLinkImpact hard_link_;
    std::set<std::wstring> directories_, linked_;
};

} // namespace pulse::ops

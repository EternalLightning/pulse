// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "create_link.h"
#include "file_identity.h"
#include <functional>

namespace pulse::ops {
struct LinkMigrationResult {
    HRESULT hr;
    std::wstring message;
};

// Worker only. Both the move and its inverse must check the source identity and
// fail on collisions. A successful move must have used the exact requested name.
using MigrationMove = std::function<HRESULT(const std::wstring&, const std::wstring&, const FileIdentity&)>;
LinkMigrationResult MigrateWithLink(const std::wstring& source, const std::wstring& folder,
    const MigrationMove& move, decltype(&CreateFileSystemLink) create_link = CreateFileSystemLink);
}

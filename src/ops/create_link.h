// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <windows.h>
#include <string>

namespace pulse::ops {
enum class LinkType { FileSymbolic, DirectorySymbolic, FileHard, Junction };

bool IsLinkDestinationPath(const std::wstring& value);
// A relative target is resolved from the directory containing the link.
DWORD CreateFileSystemLink(LinkType type, std::wstring link, std::wstring target);
}

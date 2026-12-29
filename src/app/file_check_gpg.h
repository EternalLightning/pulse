// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <atomic>
#include <string>
#include <string_view>

namespace pulse {
std::wstring FileCheckVerificationResult(bool ok, std::string_view status, bool english);
std::wstring RunFileCheckGpg(const std::wstring& file, const std::wstring& signature,
    bool sign, bool english, const std::atomic_bool& cancel);
}

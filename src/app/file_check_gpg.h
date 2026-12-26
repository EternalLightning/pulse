// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <atomic>
#include <string>

namespace pulse {
std::wstring RunFileCheckGpg(const std::wstring& file, const std::wstring& signature,
    bool sign, bool english, const std::atomic_bool& cancel);
}

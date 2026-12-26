// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "binary_transition.h"
#include <array>
#include <string>

namespace pulse::ui {
enum FileCheckAction {
    CheckFilePath, CheckFile, CheckAlgorithm, CheckReferencePath, CheckReference,
    CheckCopy, CheckSave, CheckSign, CheckRun, CheckCancel, CheckActionCount
};
inline constexpr const wchar_t* kCheckAlgorithms[] = {L"MD5", L"SHA-1", L"SHA-256", L"SHA-384", L"SHA-512"};

struct FileCheckCard {
    std::wstring file, reference, status;
    std::array<std::wstring, 5> values;
    int algorithm = 2; // SHA-256
    int focused_path = -1;
    bool busy = false;
    float hash_progress = 1, status_progress = 1;
    std::wstring outgoing_hash, outgoing_status;

    const std::wstring& DisplayHash() const {
        return values[algorithm].empty() ? outgoing_hash : values[algorithm];
    }
    const std::wstring& DisplayStatus() const {
        return status.empty() ? outgoing_status : status;
    }

    bool Enabled(int action, int card) const {
        if (busy) return action == CheckCancel;
        switch (action) {
        case CheckCancel: return false;
        case CheckAlgorithm: return !card || reference.find_first_of(L"\\/:.") == std::wstring::npos;
        case CheckCopy:
        case CheckSave: return !card && !values[algorithm].empty();
        case CheckSign: return !card && !file.empty() && !reference.empty();
        case CheckRun: return !file.empty() && (!card || !reference.empty());
        default: return true;
        }
    }
};
struct FileCheckMotion {
    BinaryTransition hash, status;
    std::wstring last_hash, last_status;

    bool Tick(FileCheckCard& card, uint64_t now, bool animate) {
        const auto update = [&](BinaryTransition& track, const std::wstring& text,
                                std::wstring& previous, std::wstring& outgoing) {
            track.Tick(!text.empty(), now, animate, BinaryTransition::kDisclosureMs);
            if (!text.empty() || !track.Pending()) previous = text;
            outgoing = text.empty() ? previous : std::wstring{};
            return track.value;
        };
        card.hash_progress = update(hash, card.values[card.algorithm], last_hash, card.outgoing_hash);
        card.status_progress = update(status, card.status, last_status, card.outgoing_status);
        return hash.Pending() || status.Pending();
    }
};

using FileCheckView = std::array<FileCheckCard, 2>;
}

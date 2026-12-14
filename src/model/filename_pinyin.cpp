// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "filename_pinyin.h"
#include "search_expression.h"
#include <algorithm>
#include <array>
#include <bit>
#include <span>
#include <string_view>
#include <utility>
#include <vector>
namespace pinyin {
template<uint16_t N> struct PinyinCombination { uint16_t n; uint16_t pinyin[N]; };
struct PinyinRange { char32_t begin, end; const uint16_t* table; };
}
#include "../../third_party/ib-pinyin-cpp/ascii_data.inc"
#undef P
#undef F
namespace pulse::index {
namespace {
char32_t ReadCharacter(std::wstring_view text, size_t pos, size_t& width) {
    char32_t c = text[pos];
    width = 1;
    if (c >= 0xd800 && c <= 0xdbff && pos + 1 < text.size()) {
        const char32_t lo = text[pos + 1];
        if (lo >= 0xdc00 && lo <= 0xdfff) {
            c = 0x10000 + ((c - 0xd800) << 10) + lo - 0xdc00;
            width = 2;
        }
    }
    return c;
}
uint16_t PronunciationIndex(char32_t c) {
    if (c < 128) return 65535;
    for (const auto& range : pinyin::pinyin_ranges)
        if (c >= range.begin && c <= range.end) return range.table[c - range.begin];
    return 65535;
}
template<class F> void ReadingsByIndex(uint16_t idx, F&& fn) {
    if (idx == 65535) return;
    if (idx < 1514) fn(pinyin::pinyins[idx]);
    else if (idx - 1514 < 1104) {
        const auto& combination = pinyin::pinyin_combinations[idx - 1514];
        for (uint16_t i = 0; i < combination.n; ++i) fn(pinyin::pinyins[combination.pinyin[i]]);
    }
}
template<class F> void Readings(char32_t c, F&& fn) {
    ReadingsByIndex(PronunciationIndex(c), std::forward<F>(fn));
}
bool Latin(wchar_t c) { return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z'); }
// Each character is one transition. Merge equal query offsets instead of expanding
// polyphonic filenames into a Cartesian product. Space is O(query length).
PinyinMatch Match(std::wstring_view name, std::wstring_view query, bool initials,
                  std::span<size_t> starts) {
    const size_t absent = static_cast<size_t>(-1);
    const auto* fold = FoldTable();
    std::fill(starts.begin(), starts.end(), absent);
    size_t furthest = 0;
    for (size_t pos = 0; pos < name.size();) {
        size_t width;
        const char32_t c = ReadCharacter(name, pos, width);
        const uint16_t pronunciation = PronunciationIndex(c);
        starts[0] = pos;
        // Every transition advances the query. Visiting offsets backwards lets
        // us reuse one row without consuming the same character twice.
        size_t remaining = furthest + 1;
        furthest = 0;
        while (remaining) {
            const size_t offset = --remaining;
            const size_t start = starts[offset];
            if (start == absent) continue;
            starts[offset] = absent;
            auto advance = [&](size_t count) {
                const size_t dest = offset + count;
                starts[dest] = (std::min)(starts[dest], start);
                furthest = (std::max)(furthest, dest);
            };
            if (width <= query.size() - offset) {
                bool same = true;
                for (size_t j = 0; j < width; ++j)
                    if (fold[name[pos + j]] != fold[query[offset + j]]) same = false;
                if (same) advance(width);
            }
            ReadingsByIndex(pronunciation, [&](std::string_view reading) {
                if (reading.empty() || fold[query[offset]] != static_cast<wchar_t>(reading[0])) return;
                const size_t count = (std::min)(reading.size(), query.size() - offset);
                if (initials && count > 1) advance(1);
                for (size_t j = 1; j < count; ++j)
                    if (fold[query[offset + j]] != static_cast<wchar_t>(reading[j])) return;
                advance(count);
            });
        }
        if (starts.back() != absent)
            return {initials ? PinyinMatchKind::Initials : PinyinMatchKind::Full,
                    static_cast<uint32_t>(starts.back()),
                    static_cast<uint32_t>(pos + width - starts.back())};
        pos += width;
    }
    return {};
}
}
bool PinyinEligible(std::wstring_view query) {
    bool previous = false;
    for (wchar_t c : query) {
        const bool latin = Latin(c);
        if (latin && previous) return true;
        previous = latin;
    }
    return false;
}
bool HasPinyinCharacters(std::wstring_view name) {
    for (size_t i = 0; i < name.size();) {
        size_t width;
        if (PronunciationIndex(ReadCharacter(name, i, width)) != 65535) return true;
        i += width;
    }
    return false;
}
uint32_t PinyinCandidateLetters(std::wstring_view name) {
    uint32_t mask = 0;
    for (size_t i = 0; i < name.size();) {
        size_t width;
        const auto c = ReadCharacter(name, i, width);
        if (c < 128 && Latin(static_cast<wchar_t>(c))) mask |= 1u << (FoldChar(static_cast<wchar_t>(c)) - L'a');
        Readings(c, [&](std::string_view r) {
            if (!r.empty() && r[0] >= 'a' && r[0] <= 'z') mask |= 1u << (r[0] - 'a');
        });
        i += width;
    }
    return mask;
}
PinyinPairMask PinyinCandidatePairs(std::wstring_view name) {
    PinyinPairMask pairs{};
    const auto* fold = FoldTable();
    uint32_t previous_ends = 0;
    auto add_pair = [&](unsigned first, unsigned second) {
        const unsigned index = first * 26 + second;
        pairs[index / 64] |= 1ull << (index % 64);
    };
    for (size_t pos = 0; pos < name.size();) {
        size_t width;
        const auto c = ReadCharacter(name, pos, width);
        uint32_t starts = 0, ends = 0;
        if (c < 128) {
            const auto letter = static_cast<unsigned>(fold[c] - L'a');
            if (letter < 26) starts = ends = 1u << letter;
        } else {
            Readings(c, [&](std::string_view reading) {
                if (reading.empty()) return;
                starts |= 1u << (reading.front() - 'a');
                // The same character may emit a complete syllable or its initial.
                ends |= (1u << (reading.back() - 'a')) | (1u << (reading.front() - 'a'));
                for (size_t i = 1; i < reading.size(); ++i)
                    add_pair(static_cast<unsigned>(reading[i - 1] - 'a'), static_cast<unsigned>(reading[i] - 'a'));
            });
        }
        for (; previous_ends; previous_ends &= previous_ends - 1) {
            const auto first = static_cast<unsigned>(std::countr_zero(previous_ends));
            for (uint32_t mask = starts; mask; mask &= mask - 1)
                add_pair(first, static_cast<unsigned>(std::countr_zero(mask)));
        }
        previous_ends = ends;
        pos += width;
    }
    return pairs;
}
PinyinMatch FindPinyinMatch(std::wstring_view name, std::wstring_view query) {
    if (!PinyinEligible(query) || !HasPinyinCharacters(name)) return {};
    std::array<size_t, 64> local;
    std::vector<size_t> large;
    if (query.size() >= local.size()) large.resize(query.size() + 1);
    const std::span<size_t> starts(large.empty() ? local.data() : large.data(), query.size() + 1);
    const auto full = Match(name, query, false, starts);
    return full ? full : Match(name, query, true, starts);
}
}

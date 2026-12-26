// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "content_search.h"
#include "content_scope.h"
#include "document_reader.h"
#include "../common/file_identity.h"
#include "../common/text_decode.h"
#include "../common/path_utils.h"
#include "../common/unique_resource.h"
#include "../fs/cloud_state.h"

#include <windows.h>
#include <bcrypt.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <cwctype>
#include <deque>
#include <future>
#include <map>
#include <set>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace pulse::index {
namespace {

struct CloseHashFile { void operator()(HANDLE value) const noexcept { CloseHandle(value); } };
struct CloseHashAlgorithm { void operator()(BCRYPT_ALG_HANDLE value) const noexcept { BCryptCloseAlgorithmProvider(value, 0); } };
struct CloseHash { void operator()(BCRYPT_HASH_HANDLE value) const noexcept { BCryptDestroyHash(value); } };
using HashFileOwner = UniqueResource<HANDLE, nullptr, CloseHashFile>;
using HashAlgorithmOwner = UniqueResource<BCRYPT_ALG_HANDLE, nullptr, CloseHashAlgorithm>;
using HashOwner = UniqueResource<BCRYPT_HASH_HANDLE, nullptr, CloseHash>;

struct Candidate {
    std::wstring path;
    std::wstring name;
    uint64_t size = 0;
    uint64_t modified = 0;
    std::array<uint8_t, 16> file_id{};
    uint64_t volume = 0;
};

uint64_t FileTimeValue(const FILETIME& value) {
    ULARGE_INTEGER result{};
    result.LowPart = value.dwLowDateTime;
    result.HighPart = value.dwHighDateTime;
    return result.QuadPart;
}

std::wstring FileName(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

size_t FindText(std::wstring_view text_value, std::wstring_view needle,
                bool case_sensitive, bool whole_word, const std::atomic<bool>* cancelled = nullptr) {
    if (needle.empty()) return std::wstring_view::npos;
    std::array<wchar_t, 128> folded{};
    if (!case_sensitive) for (size_t i = 0; i < folded.size(); ++i) folded[i] = static_cast<wchar_t>(towlower(static_cast<wchar_t>(i)));
    auto equal = [case_sensitive, &folded](wchar_t left, wchar_t right) {
        if (left == right) return true;
        if (case_sensitive) return false;
        return (static_cast<unsigned>(left) < folded.size() ? folded[left] : towlower(left)) ==
            (static_cast<unsigned>(right) < folded.size() ? folded[right] : towlower(right));
    };
    auto word_char = [](wchar_t c) {
        return iswalnum(c) || static_cast<unsigned>(c) > 127;
    };
    auto from = text_value.begin();
    while (from <= text_value.end()) {
        if (cancelled && cancelled->load()) return std::wstring_view::npos;
        auto until = text_value.end();
        constexpr size_t slice = 16384;
        if (cancelled && static_cast<size_t>(until - from) > slice + needle.size()) until = from + slice + needle.size() - 1;
        const auto found = std::search(from, until,
                                       needle.begin(), needle.end(), equal);
        if (found == until) {
            if (until == text_value.end()) return std::wstring_view::npos;
            from += slice; continue;
        }
        const size_t pos = static_cast<size_t>(found - text_value.begin());
        if (!whole_word) return pos;
        const bool left_ok = pos == 0 || !word_char(text_value[pos - 1]);
        const bool right_ok = pos + needle.size() >= text_value.size() ||
                              !word_char(text_value[pos + needle.size()]);
        if (left_ok && right_ok) return pos;
        from = found + 1;
    }
    return std::wstring_view::npos;
}

std::vector<std::wstring> EffectiveNeedles(const ContentSearchRequest& request) {
    if (!request.needles.empty()) return request.needles;
    std::vector<std::wstring> words;
    size_t i = 0;
    while (i < request.needle.size()) {
        while (i < request.needle.size() && iswspace(request.needle[i])) ++i;
        size_t j = i;
        while (j < request.needle.size() && !iswspace(request.needle[j])) ++j;
        if (j > i) words.push_back(request.needle.substr(i, j - i));
        i = j;
    }
    return words;
}

size_t MatchContent(std::wstring_view text, const ContentSearchRequest& request, const std::atomic<bool>* cancelled = nullptr) {
    for (const auto& excluded : request.excluded_needles) {
        if (FindText(text, excluded, request.case_sensitive, request.whole_word, cancelled) !=
            std::wstring_view::npos)
            return std::wstring_view::npos;
    }
    if (request.match_mode == ContentMatchMode::Phrase) {
        std::wstring phrase = request.needle;
        if (phrase.empty()) {
            for (const auto& word : request.needles) {
                if (!phrase.empty()) phrase.push_back(L' ');
                phrase.append(word);
            }
        }
        return FindText(text, phrase, request.case_sensitive, request.whole_word, cancelled);
    }
    const auto needles = EffectiveNeedles(request);
    if (needles.empty()) return 0;
    size_t first = std::wstring_view::npos;
    size_t any = std::wstring_view::npos;
    for (const auto& needle : needles) {
        const size_t found = FindText(text, needle, request.case_sensitive, request.whole_word, cancelled);
        if (found == std::wstring_view::npos) {
            if (request.match_mode != ContentMatchMode::AnyWord) return std::wstring_view::npos;
            continue;
        }
        if (any == std::wstring_view::npos || found < any) any = found;
        if (first == std::wstring_view::npos || found < first) first = found;
    }
    if (request.match_mode == ContentMatchMode::AnyWord) return any;
    return first;
}

ContentHit MakeContentHit(const Candidate& file, std::wstring_view content, size_t match) {
    ContentHit hit;
    hit.path = file.path;
    hit.name = file.name;
    hit.size = file.size;
    hit.modified = file.modified;
    hit.line = 1;
    for (size_t i = 0; i < match; ++i) if (content[i] == L'\n') ++hit.line;
    size_t line_start = content.rfind(L'\n', match);
    line_start = line_start == std::wstring_view::npos ? 0 : line_start + 1;
    size_t line_end = content.find(L'\n', match);
    if (line_end == std::wstring_view::npos) line_end = content.size();
    constexpr size_t kSnippetChars = 240;
    if (line_end - line_start > kSnippetChars) {
        const size_t before = (std::min)(match - line_start, kSnippetChars / 3);
        line_start = match - before;
        line_end = (std::min)(content.size(), line_start + kSnippetChars);
    }
    hit.snippet.assign(content.substr(line_start, line_end - line_start));
    for (wchar_t& c : hit.snippet) if (c == L'\r' || c == L'\n') c = L' ';
    return hit;
}


std::vector<std::wstring> EffectiveRoots(const ContentSearchRequest& request) {
    if (!request.roots.empty()) return request.roots;
    if (!request.root.empty()) return {request.root};
    return {};
}

std::wstring NormalizeWalkRoot(std::wstring path) {
    if (path.size() == 2 && path[1] == L':') path.push_back(L'\\');
    while (path.size() > 3 && (path.back() == L'\\' || path.back() == L'/')) path.pop_back();
    return path;
}

std::wstring Win32Path(const std::wstring& path) {
    if (path.size() >= 4 && path.compare(0, 4, L"\\\\?\\") == 0) return path;
    if (path.size() >= 2 && path[0] == L'\\' && path[1] == L'\\')
        return L"\\\\?\\UNC" + path.substr(1);
    return L"\\\\?\\" + path;
}

// A skipped directory counts as one entry. Its descendants are never listed.
// Only overlapping roots or explicit candidate paths need a set of names.
struct CloudSkips {
    ContentSearchProgress& progress;
    bool duplicates;
    bool overlapping;
    std::unordered_set<std::wstring> paths;

    void Record(const std::wstring& path) {
        if (duplicates && (!overlapping || paths.insert(path).second)) ++progress.skipped_cloud;
    }
};

bool LoadCandidatePaths(const ContentSearchRequest& request, const std::atomic<bool>& cancelled, CloudSkips& skipped,
                        std::vector<Candidate>& files, ContentSearchProgress& progress,
                        const ContentBatchCallback& callback) {
    progress.current_root.clear();
    progress.total_files = request.candidate_paths.size();
    if (!callback(progress, {})) return false;
    for (const auto& path : request.candidate_paths) {
        if (cancelled.load()) return false;
        if (request.skip_system_locations && ContentSystemPath(path)) continue;
        WIN32_FILE_ATTRIBUTE_DATA data{};
        if (!GetFileAttributesExW(Win32Path(path).c_str(), GetFileExInfoStandard, &data))
            continue;
        if (fs::IsCloudPlaceholder(data.dwFileAttributes)) {
            skipped.Record(path);
            continue;
        }
        if (data.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT |
                                     FILE_ATTRIBUTE_DEVICE)) continue;
        ULARGE_INTEGER size{data.nFileSizeLow, data.nFileSizeHigh};
        if (size.QuadPart < request.minimum_file_bytes) continue;
        Candidate candidate;
        candidate.path = path;
        candidate.name = FileName(path);
        candidate.size = size.QuadPart;
        candidate.modified = FileTimeValue(data.ftLastWriteTime);
        files.push_back(std::move(candidate));
    }
    progress.total_files = files.size();
    return callback(progress, {});
}

bool IsDotOrDotDot(const wchar_t* name) {
    return name[0] == L'.' && (name[1] == L'\0' || (name[1] == L'.' && name[2] == L'\0'));
}

bool ReadCandidate(const std::wstring& path, const WIN32_FIND_DATAW& data,
                   uint64_t minimum_file_bytes, Candidate& out) {
    if (data.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT |
                                 FILE_ATTRIBUTE_DEVICE)) return false;
    ULARGE_INTEGER size{data.nFileSizeLow, data.nFileSizeHigh};
    if (size.QuadPart < minimum_file_bytes) return false;
    out.path = path;
    out.name = FileName(path);
    out.size = size.QuadPart;
    out.modified = FileTimeValue(data.ftLastWriteTime);
    return true;
}

HANDLE OpenDirectoryListing(const std::wstring& dir, WIN32_FIND_DATAW& data) {
    const std::wstring query = JoinContentPath(Win32Path(dir), L"*");
    HANDLE find = FindFirstFileExW(query.c_str(), FindExInfoBasic, &data,
        FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (find != INVALID_HANDLE_VALUE) return find;
    return FindFirstFileExW(query.c_str(), FindExInfoBasic, &data,
        FindExSearchNameMatch, nullptr, 0);
}

bool EnumerateCandidates(const ContentSearchRequest& request,
                         const std::atomic<bool>& cancelled, CloudSkips& skipped,
                         std::vector<Candidate>& files, ContentSearchProgress& progress,
                         const ContentBatchCallback& callback,
                         const ContentSearchEnumerationHooks* hooks) {
    const auto roots = EffectiveRoots(request);
    if (roots.empty()) {
        progress.error = ERROR_INVALID_PARAMETER;
        return false;
    }
    auto last_progress = std::chrono::steady_clock::now();
    uint64_t visited = 0;
    uint64_t last_published = 0;
    auto publish_progress = [&](bool force) {
        if (request.mode == ContentSearchMode::Duplicates)
            progress.scanned_files = visited;
        const auto now = std::chrono::steady_clock::now();
        if (!force && visited - last_published < 32 &&
            now - last_progress < std::chrono::milliseconds(100)) return true;
        last_progress = now;
        last_published = visited;
        return callback(progress, {});
    };
    DWORD last_error = ERROR_SUCCESS;
    for (const auto& root : roots) {
        if (cancelled.load()) return false;
        progress.current_root = root;
        if (!publish_progress(true)) return false;
        std::deque<std::wstring> queue{NormalizeWalkRoot(root)};
        while (!queue.empty() && !cancelled.load()) {
            const auto dir = std::move(queue.front());
            queue.pop_front();
            if (request.skip_system_locations && ContentSystemPath(dir)) continue;
            const DWORD directory_attrs = GetFileAttributesW(Win32Path(dir).c_str());
            if (directory_attrs != INVALID_FILE_ATTRIBUTES && fs::IsCloudPlaceholder(directory_attrs)) {
                skipped.Record(dir);
                continue;
            }
            WIN32_FIND_DATAW data{};
            HANDLE find = hooks && hooks->first ? hooks->first(dir, data) : OpenDirectoryListing(dir, data);
            if (find == INVALID_HANDLE_VALUE) {
                const DWORD error = GetLastError();
                if (error != ERROR_FILE_NOT_FOUND && error != ERROR_NO_MORE_FILES) last_error = error;
                continue;
            }
            do {
                if (cancelled.load()) {
                    FindClose(find);
                    return false;
                }
                if (IsDotOrDotDot(data.cFileName)) continue;
                const DWORD attributes = data.dwFileAttributes;
                const bool is_dir = (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                const auto path = JoinContentPath(dir, data.cFileName);
                if (request.skip_system_locations && ContentSystemPath(path)) continue;
                if (fs::IsCloudPlaceholder(attributes)) {
                    skipped.Record(path);
                    continue;
                }
                if (is_dir) {
                    if (attributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
                    if (request.recursive)
                        queue.push_back(path);
                    continue;
                }
                ++visited;
                Candidate candidate;
                if (ReadCandidate(path, data,
                                  request.minimum_file_bytes, candidate))
                    files.push_back(std::move(candidate));
                if (!publish_progress(false)) {
                    FindClose(find);
                    return false;
                }
            } while (hooks && hooks->next ? hooks->next(find, data) : FindNextFileW(find, &data));
            const DWORD error = GetLastError();
            if (error != ERROR_NO_MORE_FILES) last_error = error;
            FindClose(find);
            if (!publish_progress(false)) return false;
        }
    }
    if (last_error) progress.error = last_error;
    if (request.mode == ContentSearchMode::Duplicates)
        progress.scanned_files = visited;
    if (!publish_progress(true)) return false;
    return !cancelled.load();
}

struct HashRead {
    uint64_t bytes = 0;
    bool cloud = false;
    bool started = false;
    bool complete = false;
    std::array<uint8_t, 32> digest{};

    bool SkipCloud(DWORD attrs) {
        cloud = attrs != INVALID_FILE_ATTRIBUTES && fs::IsCloudPlaceholder(attrs);
        return cloud;
    }
};

// File identity is fixed for the lifetime of this handle. Check it again on
// a new open after sampling, and check mutable metadata after every full read.
bool CheckHashFile(HANDLE handle, Candidate& file, HashRead& read, bool opening) {
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(handle, &info) || read.SkipCloud(info.dwFileAttributes) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE)) ||
        !file.modified || FileTimeValue(info.ftLastWriteTime) != file.modified ||
        ((static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow) != file.size) return false;
    if (!opening) return true;
    FileIdentity identity;
    if (!ReadFileIdentity(handle, identity) || !identity.extended || !identity.Valid() ||
        !identity.value.VolumeSerialNumber) return false;
    if (file.volume) return file.volume == identity.value.VolumeSerialNumber &&
        std::memcmp(file.file_id.data(), identity.value.FileId.Identifier, file.file_id.size()) == 0;
    file.volume = identity.value.VolumeSerialNumber;
    std::memcpy(file.file_id.data(), identity.value.FileId.Identifier, file.file_id.size());
    return true;
}

HashFileOwner OpenHashFile(Candidate& file, DWORD flags, HashRead& read) {
    const auto path = Win32Path(file.path);
    const auto attrs = GetFileAttributesW(path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || read.SkipCloud(attrs) ||
        (attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE)))
        return HashFileOwner{};
    HANDLE handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OPEN_NO_RECALL | flags, nullptr);
    HashFileOwner owner(handle == INVALID_HANDLE_VALUE ? nullptr : handle);
    if (!owner.get()) read.SkipCloud(GetFileAttributesW(path.c_str()));
    else if (!CheckHashFile(handle, file, read, true)) owner.reset();
    return owner;
}

constexpr DWORD kSample = 64 * 1024;
struct HashWorkspace {
    HashAlgorithmOwner algorithm;
    std::vector<uint8_t> object;
    std::vector<uint8_t> bytes;
    HashOwner ready;
    bool reusable = false;

    bool OpenProvider(ULONG flags) {
        BCRYPT_ALG_HANDLE provider = nullptr;
        if (BCryptOpenAlgorithmProvider(&provider, BCRYPT_SHA256_ALGORITHM, nullptr, flags) < 0) return false;
        algorithm.reset(provider);
        DWORD size = 0, returned = 0;
        if (BCryptGetProperty(provider, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&size),
                              sizeof(size), &returned, 0) < 0) return false;
        object.resize(size);
        return true;
    }

    bool Initialize() {
        reusable = OpenProvider(BCRYPT_HASH_REUSABLE_FLAG);
        return reusable || OpenProvider(0);
    }

    HashOwner BeginHash() {
        if (ready.get()) return std::move(ready);
        BCRYPT_HASH_HANDLE hash = nullptr;
        if (reusable) {
            if (BCryptCreateHash(algorithm.get(), &hash, object.data(), static_cast<ULONG>(object.size()),
                                 nullptr, 0, BCRYPT_HASH_REUSABLE_FLAG) >= 0) return HashOwner(hash);
            reusable = false;
            if (!OpenProvider(0)) return HashOwner{};
        }
        if (BCryptCreateHash(algorithm.get(), &hash, object.data(), static_cast<ULONG>(object.size()),
                             nullptr, 0, 0) < 0) return HashOwner{};
        return HashOwner(hash);
    }
};

uint64_t SampleHash(Candidate& file, HashWorkspace& workspace, const std::atomic<bool>& cancelled,
                    HashRead& result) {
    auto owner = OpenHashFile(file, FILE_FLAG_RANDOM_ACCESS, result);
    if (!owner.get()) return 0;
    auto& bytes = workspace.bytes;
    if (bytes.size() < 2 * kSample) bytes.resize(2 * kSample);
    auto read_sample = [&](uint8_t* target) {
        DWORD read = 0;
        if (cancelled.load() || !ReadFile(owner.get(), target, kSample, &read, nullptr)) return false;
        result.bytes += read;
        return read == kSample;
    };
    LARGE_INTEGER offset{};
    offset.QuadPart = static_cast<LONGLONG>(file.size - kSample);
    if (!read_sample(bytes.data()) || !SetFilePointerEx(owner.get(), offset, nullptr, FILE_BEGIN) ||
        !read_sample(bytes.data() + kSample)) {
        if (!cancelled.load()) CheckHashFile(owner.get(), file, result, false);
        return 0;
    }
    owner.reset();
    uint64_t hash = 1469598103934665603ull;
    for (size_t i = 0; i < 2 * kSample; ++i) {
        hash ^= bytes[i];
        hash *= 1099511628211ull;
    }
    return hash;
}

bool FullSha256(Candidate& file, HashWorkspace& workspace, const std::atomic<bool>& cancelled,
                HashRead& result) {
    auto owner = OpenHashFile(file, FILE_FLAG_SEQUENTIAL_SCAN, result);
    if (!owner.get()) return false;
    auto hash = workspace.BeginHash();
    if (!hash.get()) return false;
    auto& bytes = workspace.bytes;
    const auto capacity = std::min<uint64_t>(file.size, 1024 * 1024);
    if (bytes.size() < capacity) bytes.resize(capacity);
    uint64_t remaining = file.size;
    while (remaining && !cancelled.load()) {
        DWORD read = 0;
        if (!ReadFile(owner.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr)) break;
        result.bytes += read;
        if (!read || read > remaining || BCryptHashData(hash.get(), bytes.data(), read, 0) < 0) break;
        remaining -= read;
    }
    // Only a successful finish resets a reusable hash. Any early return
    // destroys the partial hash before this workspace handles the next file.
    if (cancelled.load() || !CheckHashFile(owner.get(), file, result, false) || remaining ||
        BCryptFinishHash(hash.get(), result.digest.data(), static_cast<ULONG>(result.digest.size()), 0) < 0)
        return false;
    if (workspace.reusable) workspace.ready = std::move(hash);
    return true;
}

bool RunDuplicateSearch(const ContentSearchRequest& request,
                        const std::atomic<bool>& cancelled, CloudSkips& skipped,
                        std::vector<Candidate>& files,
                        ContentSearchProgress& progress,
                        const ContentBatchCallback& callback) {
    std::map<uint64_t, std::vector<Candidate*>> by_size;
    uint64_t hash_work = 0;
    for (auto& file : files) by_size[file.size].push_back(&file);
    for (const auto& [size, candidates] : by_size)
        if (candidates.size() >= 2) hash_work += candidates.size();
    progress.phase = ContentSearchPhase::Hashing;
    progress.total_files = hash_work;
    progress.scanned_files = 0;
    if (!callback(progress, {})) return false;
    HashWorkspace workspace;
    if (hash_work && !workspace.Initialize()) {
        progress.error = ERROR_GEN_FAILURE;
        return false;
    }
    constexpr size_t min_parallel = 128;
    constexpr size_t max_chunk = 512;
    constexpr size_t max_readers = 4;
    std::array<HashWorkspace, max_readers - 1> helpers;
    bool parallel = std::any_of(by_size.begin(), by_size.end(), [](const auto& bucket) {
        return bucket.first <= 2 * kSample && bucket.second.size() >= min_parallel;
    }) && std::all_of(helpers.begin(), helpers.end(), [](auto& helper) { return helper.Initialize(); });
    std::array<HashRead, max_chunk> reads{};
    const auto account = [&](const Candidate& file, const HashRead& read) {
        progress.scanned_bytes += read.bytes;
        if (read.cloud) skipped.Record(file.path);
    };
    constexpr auto progress_interval = std::chrono::milliseconds(250);
    auto last_progress = std::chrono::steady_clock::now();
    auto publish_progress = [&] {
        const auto now = std::chrono::steady_clock::now();
        if (now - last_progress < progress_interval) return true;
        last_progress = now;
        return callback(progress, {});
    };
    uint32_t group_id = 1;
    std::vector<ContentHit> batch;
    size_t total_hits = 0;
    for (auto& [size, candidates] : by_size) {
        if (cancelled.load()) return false;
        if (candidates.size() < 2) continue;
        std::map<uint64_t, std::vector<Candidate*>> by_sample;
        // The two samples would cover the entire file. Hash it once instead.
        if (size <= 2 * kSample) {
            by_sample.emplace(1, std::move(candidates));
        } else {
            for (Candidate* candidate : candidates) {
                if (cancelled.load()) return false;
                HashRead read;
                const auto sample = SampleHash(*candidate, workspace, cancelled, read);
                account(*candidate, read);
                by_sample[sample].push_back(candidate);
                if (!publish_progress()) return false;
            }
        }
        for (auto& [sample, sampled] : by_sample) {
            if (sampled.size() < 2 || sample == 0) {
                progress.scanned_files += sampled.size();
                if (!publish_progress()) return false;
                continue;
            }
            std::map<std::array<uint8_t, 32>, std::vector<Candidate*>> exact;
            size_t chunk_limit = min_parallel;
            for (size_t start = 0; start < sampled.size();) {
                if (cancelled.load()) return false;
                // Only the scan thread publishes progress and groups, in original order.
                const auto remaining = sampled.size() - start;
                const size_t count = parallel && size <= 2 * kSample && remaining >= min_parallel
                    ? (std::min)(remaining, chunk_limit) : 1;
                const auto began = std::chrono::steady_clock::now();
                std::fill_n(reads.begin(), count, HashRead{});
                const auto read_range = [&](size_t first, size_t end, HashWorkspace& buffers) {
                    for (size_t i = first; i < end && !cancelled.load(); ++i) {
                        reads[i].started = true;
                        reads[i].complete = FullSha256(*sampled[start + i], buffers, cancelled, reads[i]);
                    }
                };
                std::array<std::future<void>, max_readers - 1> background;
                size_t foreground_end = count;
                if (count > 1) {
                    try {
                        // Assign from the end so a launch failure leaves a contiguous
                        // prefix for the caller without re-reading any assigned files.
                        for (size_t i = 0; i < helpers.size(); ++i) {
                            const size_t first = foreground_end - count / max_readers;
                            background[i] = std::async(std::launch::async, read_range,
                                first, foreground_end, std::ref(helpers[i]));
                            foreground_end = first;
                        }
                    } catch (const std::system_error&) {
                        parallel = false;
                    }
                }
                read_range(0, foreground_end, workspace);
                for (auto& task : background) if (task.valid()) task.get();
                for (size_t i = 0; i < count; ++i) {
                    if (!reads[i].started) continue;
                    Candidate* candidate = sampled[start + i];
                    account(*candidate, reads[i]);
                    if (reads[i].complete) exact[reads[i].digest].push_back(candidate);
                    ++progress.scanned_files;
                }
                start += count;
                if (cancelled.load() || !publish_progress()) return false;
                if (count > 1) {
                    // Keep slow storage on shorter batches to bound progress gaps.
                    const auto elapsed = std::chrono::steady_clock::now() - began;
                    if (elapsed > progress_interval / 2) chunk_limit = min_parallel;
                    else if (elapsed < progress_interval / 4) chunk_limit = max_chunk;
                }
            }
            for (auto& [digest, matches] : exact) {
                if (cancelled.load()) return false;
                if (matches.size() < 2) continue;
                std::set<std::pair<uint64_t, std::array<uint8_t, 16>>> identities;
                std::vector<Candidate*> unique;
                for (Candidate* match : matches) {
                    if (identities.emplace(match->volume, match->file_id).second) unique.push_back(match);
                }
                if (unique.size() < 2) continue;
                // Reaching the limit is exact until another whole group is known.
                if (request.maximum_hits && unique.size() > request.maximum_hits - total_hits) {
                    progress.truncated = true;
                    break;
                }
                total_hits += unique.size();
                for (const Candidate* match : unique) {
                    ContentHit hit;
                    hit.path = match->path;
                    hit.name = match->name;
                    hit.size = match->size;
                    hit.modified = match->modified;
                    hit.group = group_id;
                    hit.duplicate = std::make_shared<DuplicateProof>(match->volume, match->file_id, digest);
                    batch.push_back(std::move(hit));
                }
                ++group_id;
                if (batch.size() >= 64) {
                    if (cancelled.load() || !callback(progress, std::move(batch))) return false;
                    batch.clear();
                }
            }
            if (progress.truncated) break;
        }
        if (progress.truncated) break;
    }
    if (cancelled.load()) return false;
    if (!batch.empty() && !callback(progress, std::move(batch))) return false;
    return !cancelled.load();
}

} // namespace

bool MatchContentFilename(const std::wstring& path, uint64_t size, uint64_t modified, const CompiledQuery& q) {
    if (!q.path_prefix.empty()) {
        std::wstring prefix = q.path_prefix;
        std::replace(prefix.begin(), prefix.end(), L'/', L'\\');
        while (prefix.size() > 3 && prefix.back() == L'\\') prefix.pop_back();
        if (path.size() < prefix.size() || CompareStringOrdinal(path.data(), static_cast<int>(prefix.size()), prefix.data(), static_cast<int>(prefix.size()), TRUE) != CSTR_EQUAL ||
            (path.size() > prefix.size() && prefix.back() != L'\\' && path[prefix.size()] != L'\\')) return false;
    }
    const auto name = path.substr(path.find_last_of(L"\\/") + 1);
    if (q.groups.empty()) return true;
    for (const auto& group : q.groups) {
        bool match = true;
        for (const auto& term : group) {
            const bool name_ok = term.name_how == NameHow::Any || (term.name_in_path
                ? MatchPath(path, term)
                : MatchName(name.data(), static_cast<uint32_t>(name.size()), term));
            const bool ext_ok = MatchExt(name.data(), static_cast<uint32_t>(name.size()), term) != term.ext_not;
            const bool size_ok = MatchSize(size, term) != term.size_not;
            const bool date_ok = (term.date_how == DateHow::Any ||
                (modified && MatchDate(modified, term))) != term.date_not;
            if (!MatchNameAndType(name_ok, false, term) || !ext_ok || !size_ok || !date_ok) {
                match = false;
                break;
            }
        }
        if (match) return true;
    }
    return false;
}
size_t MatchCachedContent(std::wstring_view text, const ContentSearchRequest& request, const std::atomic<bool>* cancelled) {
    return MatchContent(text, request, cancelled);
}
ContentHit MakeCachedContentHit(const std::wstring& path, uint64_t size, uint64_t modified,
                               std::wstring_view content, size_t match) {
    Candidate file;
    file.path = path;
    file.name = FileName(path);
    file.size = size;
    file.modified = modified;
    return MakeContentHit(file, content, match);
}
bool RunContentSearch(const ContentSearchRequest& request, const std::atomic<bool>& cancelled,
                      ContentBatchCallback callback, const ContentSearchEnumerationHooks* hooks) {
    ContentSearchProgress progress;
    progress.generation = request.generation;
    progress.phase = ContentSearchPhase::Enumerating;
    const bool has_candidates = !request.candidate_paths.empty();
    if ((!has_candidates && EffectiveRoots(request).empty()) || !callback) {
        progress.done = true;
        progress.error = ERROR_INVALID_PARAMETER;
        if (callback) callback(progress, {});
        return false;
    }
    std::vector<Candidate> files;
    CloudSkips skipped{progress, request.mode == ContentSearchMode::Duplicates,
        request.roots.size() > 1 || request.candidate_paths.size() > 1, {}};
    if (has_candidates) {
        if (!LoadCandidatePaths(request, cancelled, skipped, files, progress, callback)) {
            progress.done = true;
            if (cancelled.load()) progress.error = ERROR_CANCELLED;
            callback(progress, {});
            return false;
        }
    } else if (!EnumerateCandidates(request, cancelled, skipped, files, progress, callback, hooks)) {
        progress.done = true;
        if (cancelled.load()) progress.error = ERROR_CANCELLED;
        callback(progress, {});
        return false;
    }
    if (request.mode == ContentSearchMode::Duplicates) {
        const bool ok = RunDuplicateSearch(request, cancelled, skipped, files, progress, callback);
        progress.done = true;
        if (cancelled.load() || (!ok && !progress.error)) progress.error = ERROR_CANCELLED;
        callback(progress, {});
        return ok && progress.error == ERROR_SUCCESS;
    }

    DocumentReadSession document_session;
    progress.total_files = files.size();
    progress.scanned_files = 0;
    if (!callback(progress, {})) return false;
    if(request.sort!=ContentResultSort::Index) std::sort(files.begin(),files.end(),[&](const Candidate& a,const Candidate& b) {
        int cmp=0;
        if(request.sort==ContentResultSort::Size) cmp=a.size<b.size ? -1:a.size>b.size ? 1:0;
        else if(request.sort==ContentResultSort::Mtime) cmp=a.modified<b.modified ? -1:a.modified>b.modified ? 1:0;
        else {
            auto key=[&](const Candidate& file) {
                if(request.sort==ContentResultSort::Path) return file.path;
                if(request.sort==ContentResultSort::Type) {const auto dot=file.name.find_last_of(L'.');return dot==std::wstring::npos ? std::wstring{}:file.name.substr(dot+1);}
                return file.name;
            };
            const auto x=key(a),y=key(b);
            cmp=CompareStringOrdinal(x.c_str(),-1,y.c_str(),-1,TRUE)-CSTR_EQUAL;
        }
        if(!cmp) cmp=CompareStringOrdinal(a.path.c_str(),-1,b.path.c_str(),-1,TRUE)-CSTR_EQUAL;
        return request.sort_desc ? cmp>0:cmp<0;
    });
    std::vector<ContentHit> batch;
    size_t total_hits = 0;
    auto last_update=GetTickCount64();
    const auto filename_query = ParseQuery(request.filename_query);
    for (const auto& file : files) {
        if (cancelled.load()) break;
        if(GetTickCount64()-last_update>=100) {
            if(!callback(progress,std::move(batch))) return false;
            batch.clear();last_update=GetTickCount64();
        }
        ++progress.scanned_files;
        const auto dot = file.name.find_last_of(L'.');
        const auto extension = dot == std::wstring::npos ? std::wstring_view{} : std::wstring_view(file.name).substr(dot);
        const auto maximum = IsExtractedDocumentExtension(extension) ? request.maximum_document_bytes : request.maximum_file_bytes;
        if (file.size > maximum || !MatchContentFilename(file.path, file.size, file.modified, filename_query)) continue;
        std::wstring content;
        uint64_t bytes = 0;
        DWORD read_error = ERROR_SUCCESS;
        if (!ReadSearchableDocument(Win32Path(file.path), maximum, content, bytes,
                &read_error, text::Encoding::Auto, [&] { return cancelled.load(); })) {
            if (read_error == ERROR_CANCELLED) break;
            if (IsIndexedContentExtension(extension))
                progress.error = read_error;
            continue;
        }
        progress.scanned_bytes += bytes;
        const size_t match = MatchContent(content, request, &cancelled);
        if (match != std::wstring::npos) {
            batch.push_back(MakeContentHit(file, content, match));
            if (++total_hits >= request.maximum_hits && request.maximum_hits) progress.truncated = true;
        }
        if ((!batch.empty() && total_hits==1) || batch.size() >= 64) {
            if (!callback(progress, std::move(batch))) return false;
            batch.clear(); last_update=GetTickCount64();
        }
        if (progress.truncated) break;
    }
    if (!batch.empty() && !callback(progress, std::move(batch))) return false;
    progress.done = true;
    if (cancelled.load()) progress.error = ERROR_CANCELLED;
    callback(progress, {});
    return !cancelled.load() && progress.error == ERROR_SUCCESS;
}

} // namespace pulse::index

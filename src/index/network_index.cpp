// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "../common/localization.h"
#include "network_index.h"
#include "search_result_order.h"
#include "index_transport_security.h"
#include "index_config.h"
#include "../common/user_storage.h"
#include "../model/search_expression.h"
#include "../common/utf8_file.h"
#include "../common/json_utils.h"
#include <algorithm>
#include <chrono>
#include <cwctype>
#include <fstream>
#include <map>
#include <optional>
#include <queue>
#include <sstream>
#include <winnetwk.h>

namespace pulse::index {
#ifdef PULSE_NETWORK_INDEX_TESTING
namespace testing {
const NetworkIndexHooks* network_hooks = nullptr;
void SetNetworkIndexHooks(const NetworkIndexHooks* hooks) { network_hooks = hooks; }
}
#endif
namespace {

HANDLE NetworkFindFirst(const wchar_t* pattern, WIN32_FIND_DATAW* find, DWORD flags) {
#ifdef PULSE_NETWORK_INDEX_TESTING
    if (testing::network_hooks && testing::network_hooks->find_first)
        return testing::network_hooks->find_first(pattern, FindExInfoBasic, find,
                                                  FindExSearchNameMatch, nullptr, flags);
#endif
    return FindFirstFileExW(pattern, FindExInfoBasic, find, FindExSearchNameMatch, nullptr, flags);
}

BOOL NetworkFindNext(HANDLE handle, WIN32_FIND_DATAW* find) {
#ifdef PULSE_NETWORK_INDEX_TESTING
    if (testing::network_hooks && testing::network_hooks->find_next)
        return testing::network_hooks->find_next(handle, find);
#endif
    return FindNextFileW(handle, find);
}

void NetworkFindClose(HANDLE handle) {
#ifdef PULSE_NETWORK_INDEX_TESTING
    if (testing::network_hooks && testing::network_hooks->find_close) {
        testing::network_hooks->find_close(handle);
        return;
    }
#endif
    FindClose(handle);
}

DWORD UniversalNetworkName(LPCWSTR path, DWORD level, LPVOID buffer, LPDWORD bytes) {
#ifdef PULSE_NETWORK_INDEX_TESTING
    if (testing::network_hooks && testing::network_hooks->universal_name)
        return testing::network_hooks->universal_name(path, level, buffer, bytes);
#endif
    return WNetGetUniversalNameW(path, level, buffer, bytes);
}

#pragma pack(push, 1)
struct NetworkHeader {
    char magic[4];
    uint32_t version;
    uint64_t item_count;
    uint64_t records_off;
    uint64_t pool_off;
    uint64_t pool_chars;
};

struct NetworkRecord {
    uint32_t path_off;
    uint32_t path_len;
    uint32_t name_off;
    uint16_t name_len;
    uint16_t flags;
    uint64_t size;
    uint64_t mtime;
};
#pragma pack(pop)

constexpr uint32_t kNetworkVersion = 1;
constexpr uint16_t kRecordDirectory = 1;
constexpr uint64_t kMaxConfigBytes = 4ull * 1024 * 1024;
constexpr auto kWatchedReconcileInterval = std::chrono::minutes(30);
constexpr auto kUnwatchedReconcileInterval = std::chrono::minutes(5);
constexpr auto kFirstRetry = std::chrono::seconds(15);
constexpr auto kMaxRetry = std::chrono::seconds(kUnwatchedReconcileInterval);
constexpr auto kCrawlWakeInterval = std::chrono::milliseconds(250);
constexpr auto kWatchBatchInterval = std::chrono::milliseconds(250);
constexpr size_t kMaxChangedPaths = 256;
constexpr size_t kShardWriteBuffer = 64 * 1024;

void SetError(std::wstring* error, const std::wstring& value) {
    if (error) *error = value;
}

std::wstring Win32Message(DWORD code) {
    wchar_t* message = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                       FORMAT_MESSAGE_IGNORE_INSERTS,
                   nullptr, code, 0, reinterpret_cast<wchar_t*>(&message), 0, nullptr);
    std::wstring out = l10n::Format(l10n::StringId::NetworkIndexErrorCodeFormat, code);
    if (message) {
        while (*message && iswspace(message[wcslen(message) - 1]))
            message[wcslen(message) - 1] = 0;
        out += L"：";
        out += message;
        LocalFree(message);
    }
    return out;
}

bool ReadBytes(const std::wstring& path, std::vector<uint8_t>& bytes, std::wstring* error) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        SetError(error, Win32Message(GetLastError()));
        return false;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 ||
        static_cast<uint64_t>(size.QuadPart) > kMaxConfigBytes) {
        const DWORD code = GetLastError() == ERROR_SUCCESS ? ERROR_FILE_TOO_LARGE : GetLastError();
        CloseHandle(file);
        SetError(error, Win32Message(code));
        return false;
    }
    bytes.resize(static_cast<size_t>(size.QuadPart));
    size_t done = 0;
    while (done < bytes.size()) {
        DWORD read = 0;
        const DWORD remaining = static_cast<DWORD>((std::min)(
            bytes.size() - done, static_cast<size_t>(UINT32_MAX)));
        if (!ReadFile(file, bytes.data() + done, remaining, &read, nullptr) || read == 0) {
            const DWORD code = GetLastError() == ERROR_SUCCESS ? ERROR_HANDLE_EOF : GetLastError();
            CloseHandle(file);
            SetError(error, Win32Message(code));
            return false;
        }
        done += read;
    }
    CloseHandle(file);
    return true;
}

bool WriteBytesAtomic(const std::wstring& path, const std::vector<uint8_t>& bytes,
                      std::wstring* error) {
    const std::wstring temp = path + L".tmp";
    HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        SetError(error, Win32Message(GetLastError()));
        return false;
    }
    size_t done = 0;
    while (done < bytes.size()) {
        DWORD written = 0;
        const DWORD remaining = static_cast<DWORD>((std::min)(
            bytes.size() - done, static_cast<size_t>(UINT32_MAX)));
        if (!WriteFile(file, bytes.data() + done, remaining, &written, nullptr) || written == 0) {
            const DWORD code = GetLastError() == ERROR_SUCCESS ? ERROR_WRITE_FAULT : GetLastError();
            CloseHandle(file);
            DeleteFileW(temp.c_str());
            SetError(error, Win32Message(code));
            return false;
        }
        done += written;
    }
    if (!FlushFileBuffers(file)) {
        const DWORD code = GetLastError();
        CloseHandle(file);
        DeleteFileW(temp.c_str());
        SetError(error, Win32Message(code));
        return false;
    }
    CloseHandle(file);
    if (!MoveFileExW(temp.c_str(), path.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        SetError(error, Win32Message(GetLastError()));
        DeleteFileW(temp.c_str());
        return false;
    }
    return true;
}

bool EqualPath(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}

bool StartsWithPath(const std::wstring_view value, const std::wstring_view prefix) {
    if (prefix.empty()) return true;
    if (value.size() < prefix.size()) return false;
    if (CompareStringOrdinal(value.data(), static_cast<int>(prefix.size()), prefix.data(),
                             static_cast<int>(prefix.size()), TRUE) != CSTR_EQUAL) return false;
    return value.size() == prefix.size() || prefix.back() == L'\\' ||
           value[prefix.size()] == L'\\';
}

std::wstring LongPath(const std::wstring& path) {
    if (path.rfind(L"\\\\?\\", 0) == 0) return path;
    if (path.rfind(L"\\\\", 0) == 0) return L"\\\\?\\UNC\\" + path.substr(2);
    return L"\\\\?\\" + path;
}

uint64_t HashPath(const std::wstring& path) {
    uint64_t hash = 1469598103934665603ull;
    for (wchar_t c : path) {
        const wchar_t folded = static_cast<wchar_t>(towupper(c));
        hash ^= static_cast<uint16_t>(folded);
        hash *= 1099511628211ull;
    }
    return hash;
}

std::wstring Hex64(uint64_t value) {
    wchar_t buffer[17]{};
    swprintf_s(buffer, L"%016llX", static_cast<unsigned long long>(value));
    return buffer;
}

std::wstring NetworkDataDir() {
    const std::wstring base = UserIndexRoot();
    if (base.empty()) return {};
    const auto identity = transport::Identity::Current();
    const auto suffix = identity.Suffix();
    if (suffix.empty()) return {};
    const std::wstring parent = base + L"\\NetworkIndex";
    if (!CreateDirectoryW(parent.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return {};
    const std::wstring dir = parent + L"\\" + suffix;
    if (!CreateDirectoryW(dir.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
        return {};
    return dir;
}

std::wstring ShardPath(const std::wstring& root, int slot = -1) {
#ifdef PULSE_NETWORK_INDEX_TESTING
    if (testing::network_hooks && !testing::network_hooks->shard_base.empty()) {
        return testing::network_hooks->shard_base +
               (slot >= 0 ? L"-" + std::to_wstring(slot) : L"") + L".bin";
    }
#endif
    const std::wstring dir = NetworkDataDir();
    if (dir.empty()) return {};
    std::wstring path = dir + L"\\network-" + Hex64(HashPath(root));
    if (slot >= 0) path += L"-" + std::to_wstring(slot);
    return path + L".bin";
}

bool WriteAll(HANDLE file, const void* data, size_t bytes) {
    const auto* cursor = static_cast<const uint8_t*>(data);
    while (bytes) {
        const DWORD chunk = static_cast<DWORD>((std::min)(bytes, static_cast<size_t>(1u << 30)));
        DWORD written = 0;
        if (!WriteFile(file, cursor, chunk, &written, nullptr) || written != chunk) return false;
        cursor += written;
        bytes -= written;
    }
    return true;
}

uint64_t FileTimeValue(const FILETIME& value) {
    return (static_cast<uint64_t>(value.dwHighDateTime) << 32) | value.dwLowDateTime;
}

bool CopyHandle(HANDLE source, HANDLE destination) {
    LARGE_INTEGER zero{};
    if (!SetFilePointerEx(source, zero, nullptr, FILE_BEGIN)) return false;
    std::vector<uint8_t> buffer(1024 * 1024);
    for (;;) {
        DWORD read = 0;
        if (!ReadFile(source, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr))
            return false;
        if (!read) return true;
        if (!WriteAll(destination, buffer.data(), read)) return false;
    }
}

class ShardBuilder {
public:
    explicit ShardBuilder(const std::wstring& base) {
        if (base.empty()) return;
        records_path_ = base + L".records.tmp";
        pool_path_ = base + L".pool.tmp";
        records_ = CreateFileW(records_path_.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, nullptr);
        pool_ = CreateFileW(pool_path_.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                            CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, nullptr);
    }

    ~ShardBuilder() {
        if (records_ != INVALID_HANDLE_VALUE) CloseHandle(records_);
        if (pool_ != INVALID_HANDLE_VALUE) CloseHandle(pool_);
        DeleteFileW(records_path_.c_str());
        DeleteFileW(pool_path_.c_str());
    }

    bool Valid() const {
        return records_ != INVALID_HANDLE_VALUE && pool_ != INVALID_HANDLE_VALUE;
    }

    bool Add(std::wstring_view path, const WIN32_FIND_DATAW& find) {
        const size_t name_length = wcslen(find.cFileName);
        if (name_length > UINT16_MAX || name_length > path.size() || path.size() > UINT32_MAX) return false;
        NetworkRecord record{};
        record.name_len = static_cast<uint16_t>(name_length);
        record.name_off = static_cast<uint32_t>(path.size() - name_length);
        record.flags = (find.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? kRecordDirectory : 0;
        record.size = (static_cast<uint64_t>(find.nFileSizeHigh) << 32) | find.nFileSizeLow;
        record.mtime = FileTimeValue(find.ftLastWriteTime);
        return Add(path, record);
    }

    bool Add(std::wstring_view path, NetworkRecord record) {
        if (!Valid() || path.size() > UINT32_MAX || pool_chars_ > UINT32_MAX - path.size())
            return false;
        record.path_off = static_cast<uint32_t>(pool_chars_);
        record.path_len = static_cast<uint32_t>(path.size());
        record_buffer_.push_back(record);
        pool_buffer_.append(path);
        ++count_;
        pool_chars_ += path.size();
        return (record_buffer_.size() * sizeof(record) < kShardWriteBuffer &&
                pool_buffer_.size() * sizeof(wchar_t) < kShardWriteBuffer) || Flush();
    }

    uint64_t Count() const { return count_; }

    bool Write(const std::wstring& path) {
        if (!Valid() || !Flush()) return false;
        HANDLE output = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
        if (output == INVALID_HANDLE_VALUE) return false;
        NetworkHeader header{{'P', 'N', 'E', 'T'}, kNetworkVersion, count_,
                             sizeof(NetworkHeader),
                             sizeof(NetworkHeader) + count_ * sizeof(NetworkRecord),
                             pool_chars_};
        const bool ok = WriteAll(output, &header, sizeof(header)) &&
                        CopyHandle(records_, output) && CopyHandle(pool_, output) &&
                        FlushFileBuffers(output);
        CloseHandle(output);
        return ok;
    }

private:
    bool Flush() {
        const bool ok = WriteAll(records_, record_buffer_.data(), record_buffer_.size() * sizeof(NetworkRecord)) &&
                        WriteAll(pool_, pool_buffer_.data(), pool_buffer_.size() * sizeof(wchar_t));
        record_buffer_.clear();
        pool_buffer_.clear();
        return ok;
    }

    std::wstring records_path_;
    std::wstring pool_path_;
    HANDLE records_ = INVALID_HANDLE_VALUE;
    HANDLE pool_ = INVALID_HANDLE_VALUE;
    std::vector<NetworkRecord> record_buffer_;
    std::wstring pool_buffer_;
    uint64_t count_ = 0;
    uint64_t pool_chars_ = 0;
};

bool MatchNetworkRecord(const NetworkRecord& record, std::wstring_view path,
                        std::wstring_view name, const CompiledQuery& query,
                        bool folders_only) {
    const bool is_dir = (record.flags & kRecordDirectory) != 0;
    if (folders_only && !is_dir) return false;
    if (query.groups.empty()) return true;
    auto match_term = [&](const Term& term) {
        if (!term.exts.empty()) {
            bool ok = MatchExt(name.data(), static_cast<uint32_t>(name.size()), term);
            if (term.ext_not) ok = !ok;
            if (!ok) return false;
        }
        if (term.size_how != SizeHow::Any) {
            bool ok = MatchSize(record.size, term);
            if (term.size_not) ok = !ok;
            if (!ok) return false;
        }
        if (term.date_how != DateHow::Any) {
            bool ok = record.mtime && MatchDate(record.mtime, term);
            if (term.date_not) ok = !ok;
            if (!ok) return false;
        }
        bool name_ok = true;
        if (term.name_how != NameHow::Any)
            name_ok = term.name_in_path ? MatchPath(path, term) :
                MatchName(name.data(), static_cast<uint32_t>(name.size()), term);
        if (!MatchNameAndType(name_ok, is_dir, term)) return false;
        return true;
    };
    for (const auto& group : query.groups) {
        bool matched = true;
        for (const auto& term : group) {
            if (!match_term(term)) {
                matched = false;
                break;
            }
        }
        if (matched) return true;
    }
    return false;
}

} // namespace

#ifdef PULSE_NETWORK_INDEX_TESTING
bool testing::MatchNetworkFilenameForTest(const Hit& hit, const CompiledQuery& query) {
    NetworkRecord record{};
    record.flags = hit.is_dir ? kRecordDirectory : 0;
    record.size = hit.size;
    record.mtime = hit.mtime;
    return MatchNetworkRecord(record, hit.path, hit.name, query, false);
}
#endif

struct NetworkIndex::Shard {
    HANDLE file = INVALID_HANDLE_VALUE;
    HANDLE mapping = nullptr;
    const uint8_t* view = nullptr;
    size_t bytes = 0;
    const NetworkRecord* records = nullptr;
    const wchar_t* pool = nullptr;
    size_t count = 0;
    int slot = -1;
    uint64_t modified = 0;

    ~Shard() {
        if (view) UnmapViewOfFile(view);
        if (mapping) CloseHandle(mapping);
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    }

    static std::shared_ptr<Shard> Open(const std::wstring& path, int slot = -1) {
        auto shard = std::make_shared<Shard>();
        shard->file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (shard->file == INVALID_HANDLE_VALUE) return {};
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(shard->file, &size) || size.QuadPart < sizeof(NetworkHeader) ||
            static_cast<uint64_t>(size.QuadPart) > SIZE_MAX) return {};
        FILETIME write_time{};
        GetFileTime(shard->file, nullptr, nullptr, &write_time);
        shard->modified = FileTimeValue(write_time);
        shard->slot = slot;
        shard->bytes = static_cast<size_t>(size.QuadPart);
        shard->mapping = CreateFileMappingW(shard->file, nullptr, PAGE_READONLY, 0, 0, nullptr);
        if (!shard->mapping) return {};
        shard->view = static_cast<const uint8_t*>(MapViewOfFile(shard->mapping, FILE_MAP_READ, 0, 0, 0));
        if (!shard->view) return {};
        const auto* header = reinterpret_cast<const NetworkHeader*>(shard->view);
        if (memcmp(header->magic, "PNET", 4) != 0 || header->version != kNetworkVersion ||
            header->records_off > shard->bytes || header->pool_off > shard->bytes ||
            header->item_count > (shard->bytes - header->records_off) / sizeof(NetworkRecord) ||
            header->pool_chars > (shard->bytes - header->pool_off) / sizeof(wchar_t)) return {};
        shard->records = reinterpret_cast<const NetworkRecord*>(shard->view + header->records_off);
        shard->pool = reinterpret_cast<const wchar_t*>(shard->view + header->pool_off);
        shard->count = static_cast<size_t>(header->item_count);
        for (size_t i = 0; i < shard->count; ++i) {
            const auto& record = shard->records[i];
            if (record.path_off > header->pool_chars ||
                record.path_len > header->pool_chars - record.path_off ||
                record.name_off > record.path_len || record.name_len > record.path_len - record.name_off)
                return {};
        }
        return shard;
    }

    bool CopyWithChanges(ShardBuilder& builder, const NetworkIndex& index, const std::wstring& root,
                         uint64_t generation, const ChangedPaths& paths) const {
        struct Edit {
            WIN32_FIND_DATAW find{};
            bool exists = false;
            bool parent = false;
            bool name_changed = false;
            bool directory = false;
            bool matched = false;
        };
        std::map<std::wstring, Edit, std::less<>> edits;
        for (const auto& [path, name_changed] : paths) {
            const auto parent = path.substr(0, path.rfind(L'\\'));
            if (parent != root) edits[parent].parent = true;
            edits[path].name_changed = name_changed;
        }
        // An exact lookup also detects short names, unexpected case and directory changes.
        for (auto& [path, edit] : edits) {
            if (!index.RootStillCurrent(root, generation)) return false;
            const auto full = LongPath(path);
            const auto handle = NetworkFindFirst(full.c_str(), &edit.find, 0);
            edit.exists = handle != INVALID_HANDLE_VALUE;
            if (!edit.exists) {
                if (edit.parent || GetLastError() != ERROR_FILE_NOT_FOUND) return false;
                continue;
            }
            NetworkFindClose(handle);
            const std::wstring_view name(path.c_str() + path.rfind(L'\\') + 1);
            const DWORD attributes = edit.find.dwFileAttributes;
            edit.directory = (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            if (name != edit.find.cFileName || (edit.parent && !edit.directory) ||
                (edit.directory && (edit.name_changed || (attributes & FILE_ATTRIBUTE_REPARSE_POINT))))
                return false;
        }
        for (size_t i = 0; i < count; ++i) {
            if ((i & 4095u) == 0 && !index.RootStillCurrent(root, generation)) return false;
            const auto& record = records[i];
            const std::wstring_view path(pool + record.path_off, record.path_len);
            auto found = edits.find(path);
            if (found == edits.end()) {
                if (!builder.Add(path, record)) return false;
                continue;
            }
            auto& edit = found->second;
            if (edit.matched || edit.directory != ((record.flags & kRecordDirectory) != 0)) return false;
            edit.matched = true;
            if (edit.exists && !builder.Add(path, edit.find)) return false;
        }
        for (const auto& [path, edit] : edits) {
            if (!edit.matched && (!edit.exists || edit.directory || !builder.Add(path, edit.find))) return false;
        }
        return true;
    }
};

std::wstring NormalizeNetworkRoot(std::wstring path) {
    while (!path.empty() && iswspace(path.back())) path.pop_back();
    size_t first = 0;
    while (first < path.size() && iswspace(path[first])) ++first;
    if (first) path.erase(0, first);
    if (path.size() >= 2 && path.front() == L'\"' && path.back() == L'\"')
        path = path.substr(1, path.size() - 2);
    std::replace(path.begin(), path.end(), L'/', L'\\');
    if (path.rfind(L"\\\\?\\UNC\\", 0) == 0) path = L"\\\\" + path.substr(8);
    if (path.rfind(L"\\\\?\\", 0) == 0 || path.rfind(L"\\\\.\\", 0) == 0) return {};

    if (path.size() >= 2 && path[1] == L':') {
        DWORD bytes = 0;
        const DWORD status = UniversalNetworkName(path.c_str(), UNIVERSAL_NAME_INFO_LEVEL, nullptr, &bytes);
        if (status == ERROR_MORE_DATA && bytes) {
            std::vector<uint8_t> buffer(bytes);
            if (UniversalNetworkName(path.c_str(), UNIVERSAL_NAME_INFO_LEVEL,
                                      buffer.data(), &bytes) == NO_ERROR) {
                const auto* info = reinterpret_cast<const UNIVERSAL_NAME_INFOW*>(buffer.data());
                if (info->lpUniversalName) path = info->lpUniversalName;
            }
        }
    }
    while (path.size() > 2 && path.back() == L'\\') path.pop_back();
    if (path.rfind(L"\\\\", 0) != 0) return {};
    const size_t server_end = path.find(L'\\', 2);
    if (server_end == std::wstring::npos || server_end == 2 || server_end + 1 >= path.size()) return {};
    const size_t share_end = path.find(L'\\', server_end + 1);
    const size_t share_len = (share_end == std::wstring::npos ? path.size() : share_end) - server_end - 1;
    if (!share_len) return {};
    return path;
}

std::wstring NetworkConfigPath() {
#ifdef PULSE_NETWORK_INDEX_TESTING
    if (testing::network_hooks && !testing::network_hooks->config_path.empty())
        return testing::network_hooks->config_path;
#endif
    // The network agent can survive an app restart that relocates configuration.
    storage::Refresh();
    const std::wstring root = storage::ConfigurationRoot();
    return root.empty() ? L"" : root + L"\\network-index.json";
}

bool LoadNetworkRoots(std::vector<std::wstring>& roots, std::wstring* error) {
    const std::wstring path = NetworkConfigPath();
    if (path.empty()) {
        roots.clear();
        SetError(error, l10n::Get(l10n::StringId::NetworkIndexUserDirectoryUnavailable).c_str());
        return false;
    }
    return LoadNetworkRootsFile(path, roots, error);
}

bool LoadNetworkRootsFile(const std::wstring& path, std::vector<std::wstring>& roots,
                          std::wstring* error, NetworkConfigLoadStatus* status) {
    roots.clear();
    SetError(error, L"");
    if (status) *status = NetworkConfigLoadStatus::IoError;
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES &&
        GetLastError() == ERROR_FILE_NOT_FOUND) {
        if (status) *status = NetworkConfigLoadStatus::MissingFile;
        return true;
    }
    std::vector<uint8_t> bytes;
    if (!ReadBytes(path, bytes, error)) return false;
    if (status) *status = NetworkConfigLoadStatus::Invalid;
    std::wstring json;
    if (!pulse::DecodeUtf8Bytes(bytes, json)) {
        SetError(error, l10n::Get(l10n::StringId::NetworkIndexConfigNotUtf8).c_str());
        return false;
    }
    const pulse::json::Document document(json);
    if (!document.Is(pulse::json::Kind::Object)) {
        SetError(error, l10n::Get(l10n::StringId::NetworkIndexConfigDamaged).c_str());
        return false;
    }
    const auto* array = document.Find(L"roots");
    if (!array) {
        if (status) *status = NetworkConfigLoadStatus::MissingRoots;
        SetError(error, l10n::Get(l10n::StringId::NetworkIndexRootsMissing).c_str());
        return false;
    }
    const auto root_keys = std::count_if(document.Root().children.begin(),
        document.Root().children.end(), [](const auto& item) { return item.name == L"roots"; });
    if (root_keys != 1 || array->kind != pulse::json::Kind::Array) {
        SetError(error, l10n::Get(l10n::StringId::NetworkIndexRootsInvalid).c_str());
        return false;
    }
    std::vector<std::wstring> configured;
    for (const auto& item : array->children) {
        if (item.kind != pulse::json::Kind::String) {
            SetError(error, l10n::Get(l10n::StringId::NetworkIndexRootNotString).c_str());
            return false;
        }
        std::wstring root = NormalizeNetworkRoot(item.text);
        if (root.empty() || item.text.find(L'\0') != std::wstring::npos) {
            SetError(error, l10n::Get(l10n::StringId::NetworkIndexUncInvalid).c_str());
            return false;
        }
        if (std::none_of(configured.begin(), configured.end(), [&](const auto& existing) {
                return EqualPath(existing, root);
            })) configured.push_back(std::move(root));
    }
    roots = std::move(configured);
    if (status) *status = roots.empty() ? NetworkConfigLoadStatus::Empty : NetworkConfigLoadStatus::Loaded;
    return true;
}

bool SaveNetworkRoots(const std::vector<std::wstring>& roots, std::wstring* error) {
    const std::wstring path = NetworkConfigPath();
    if (path.empty()) {
        SetError(error, l10n::Get(l10n::StringId::NetworkIndexUserDirectoryUnavailable).c_str());
        return false;
    }
    return SaveNetworkRootsFile(path, roots, error);
}

bool SaveNetworkRootsFile(const std::wstring& path, const std::vector<std::wstring>& roots,
                          std::wstring* error) {
    // Refuse to replace a configuration we could not read completely.
    std::vector<std::wstring> existing;
    if (!LoadNetworkRootsFile(path, existing, error)) return false;
    std::wstring json = L"{\n  \"version\":1,\n  \"roots\":[";
    for (size_t i = 0; i < roots.size(); ++i) {
        std::wstring escaped;
        pulse::json::Escape(roots[i], escaped);
        if (i) json += L",";
        json += L"\n    \"" + escaped + L"\"";
    }
    if (!roots.empty()) json += L"\n  ";
    json += L"]\n}\n";
    std::vector<uint8_t> bytes;
    if (!pulse::EncodeUtf8Bytes(json, bytes)) {
        SetError(error, l10n::Get(l10n::StringId::NetworkIndexConfigEncodeFailed).c_str());
        return false;
    }
    return WriteBytesAtomic(path, bytes, error);
}

ChangeState NetworkIndex::ChangeCoverage(const std::wstring& path) const {
    const auto normalized = NormalizeNetworkRoot(NormalizeChangePath(path));
    std::lock_guard lock(mu_);
    for (const auto& root : roots_) {
        if (!EqualPath(normalized, root.info.path) &&
            !(normalized.size() > root.info.path.size() && normalized[root.info.path.size()] == L'\\' &&
              CompareStringOrdinal(normalized.c_str(), static_cast<int>(root.info.path.size()), root.info.path.c_str(), -1, TRUE) == CSTR_EQUAL)) continue;
        if (root.info.building) return ChangeState::Scanning;
        if (!root.info.online) return ChangeState::Offline;
        return ChangeState::Gap;
    }
    return ChangeState::NotCovered;
}

void NetworkIndex::SetChangeLease(const std::wstring& owner, bool enabled) {
    const bool seed = changes_.Lease(owner, enabled);
    std::lock_guard lock(change_seed_mutex_);
    if (seed) change_seed_owners_.insert(owner);
    if (!enabled) change_seed_owners_.erase(owner);
}

void NetworkIndex::SeedPendingChanges() {
    std::unordered_set<std::wstring> owners;
    { std::lock_guard lock(change_seed_mutex_); owners.swap(change_seed_owners_); }
    for (const auto& owner : owners) SeedChanges(owner);
}

void NetworkIndex::SeedChanges(const std::wstring& owner) {
    std::vector<ChangeRecord> baseline;
    const auto since = ChangeTracker::Now() - 7 * 86400;
    {
        std::lock_guard lock(mu_);
        if (std::any_of(roots_.begin(), roots_.end(), [](const auto& root) { return root.info.building; })) return;
        for (const auto& root : roots_) {
            if (!root.shard) continue;
            for (size_t i = 0; i < root.shard->count && baseline.size() < 100000; ++i) {
                const auto& record = root.shard->records[i];
                if (IsChangeJournalName(std::wstring_view(root.shard->pool + record.path_off, record.path_len))) continue;
                const auto seconds = record.mtime > 116444736000000000ULL
                    ? record.mtime / 10000000 - 11644473600ULL : record.mtime;
                if (seconds < since) continue;
                ChangeRecord event; event.path.assign(root.shard->pool + record.path_off, record.path_len);
                event.time = seconds; event.is_dir = (record.flags & kRecordDirectory) != 0;
                baseline.push_back(std::move(event));
            }
        }
    }
    changes_.Seed(owner, std::move(baseline));
}

bool NetworkIndex::ObserveChanges(const std::wstring& root, const BYTE* data, DWORD bytes,
                                  ChangedPaths& paths) {
    std::wstring old_path;
    size_t offset = 0;
    bool complete = true;
    constexpr size_t header = offsetof(FILE_NOTIFY_INFORMATION, FileName);
    while (offset + header <= bytes) {
        const auto* info = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(data + offset);
        if (!info->FileNameLength || info->FileNameLength % sizeof(wchar_t) ||
            info->FileNameLength > bytes - offset - header ||
            info->Action < FILE_ACTION_ADDED || info->Action > FILE_ACTION_RENAMED_NEW_NAME)
            return false;
        const std::wstring_view relative(info->FileName, info->FileNameLength / sizeof(wchar_t));
        if (relative.find_first_of(L"/:*?\"<>|") != relative.npos || relative.find(L'\0') != relative.npos)
            return false;
        for (size_t begin = 0;;) {
            const auto end = relative.find(L'\\', begin);
            const auto part = relative.substr(begin, end == relative.npos ? end : end - begin);
            if (part.empty() || part == L"." || part == L"..") return false;
            if (end == relative.npos) break;
            begin = end + 1;
        }
        ChangeRecord event;
        event.path = root + L"\\";
        event.path.append(relative);
        if (paths.size() <= kMaxChangedPaths)
            paths[event.path] |= info->Action != FILE_ACTION_MODIFIED;
        if (info->Action == FILE_ACTION_RENAMED_OLD_NAME) {
            if (!old_path.empty()) complete = false;
            old_path = event.path;
        } else {
            const auto attributes = GetFileAttributesW(LongPath(event.path).c_str());
            event.is_dir = attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            if (info->Action == FILE_ACTION_ADDED) event.kind = ChangeKind::Created;
            else if (info->Action == FILE_ACTION_REMOVED) event.kind = ChangeKind::Deleted;
            else if (info->Action == FILE_ACTION_RENAMED_NEW_NAME) {
                if (old_path.empty()) complete = false;
                event.kind = ChangeKind::Renamed;
                event.old_path.swap(old_path);
            }
            changes_.Record(std::move(event));
        }
        if (!info->NextEntryOffset) return complete && old_path.empty();
        if (info->NextEntryOffset > bytes - offset || info->NextEntryOffset < header + info->FileNameLength ||
            info->NextEntryOffset % alignof(FILE_NOTIFY_INFORMATION)) return false;
        offset += info->NextEntryOffset;
    }
    return false;
}

void NetworkIndex::RequestFullScan(RootState& root, Clock::time_point when) {
    root.full_due = (std::min)(root.full_due, when);
    root.full_requested = true;
    root.changed_paths.clear();
}

void NetworkIndex::QueueWatchChanges(const std::wstring& path, ChangedPaths paths, bool gap, bool watching) {
    {
        std::lock_guard lock(mu_);
        for (auto& root : roots_) {
            if (!EqualPath(root.info.path, path)) continue;
            root.info.watching = watching && root.info.online;
            const auto due = Clock::now() + kWatchBatchInterval;
            if (gap) RequestFullScan(root, due);
            else if (!root.full_requested && root.info.error.empty()) {
                if (root.changed_paths.empty()) root.batch_due = due;
                for (const auto& [changed, name_changed] : paths)
                    root.changed_paths[changed] |= name_changed;
                if (root.changed_paths.size() > kMaxChangedPaths) RequestFullScan(root, root.batch_due);
            }
            break;
        }
    }
    crawl_cv_.notify_one();
}

bool NetworkIndex::LoadConfiguration(std::vector<std::wstring>& configured) {
    std::wstring error;
    const bool loaded = LoadNetworkRoots(configured, &error);
    std::lock_guard lock(mu_);
    config_error_ = loaded ? L"" : std::move(error);
    return loaded;
}

std::wstring NetworkIndex::ConfigurationError() const {
    std::lock_guard lock(mu_);
    return config_error_;
}

void NetworkIndex::RefreshConfiguration() {
    const auto path = NetworkConfigPath();
    WIN32_FILE_ATTRIBUTE_DATA attributes{};
    const bool exists = GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &attributes) != FALSE;
    const DWORD error = exists ? ERROR_SUCCESS : GetLastError();
    if (!exists && error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) return;
    const uint64_t stamp = exists ? (static_cast<uint64_t>(attributes.ftLastWriteTime.dwHighDateTime) << 32) |
        attributes.ftLastWriteTime.dwLowDateTime : 0;
    const uint64_t size = exists ? (static_cast<uint64_t>(attributes.nFileSizeHigh) << 32) | attributes.nFileSizeLow : 0;
    std::lock_guard lock(mu_);
    if (configuration_path_ == path && configuration_stamp_ == stamp && configuration_size_ == size) return;
    std::vector<std::wstring> configured;
    if (!LoadNetworkRoots(configured, &config_error_)) return;
    configuration_path_ = path;
    configuration_stamp_ = stamp;
    configuration_size_ = size;
    const bool unchanged = configured.size() == roots_.size() &&
        std::all_of(configured.begin(), configured.end(), [&](const auto& value) {
            return std::any_of(roots_.begin(), roots_.end(), [&](const auto& root) { return EqualPath(root.info.path, value); });
        });
    if (unchanged) return;
    std::vector<RootState> next;
    for (const auto& value : configured) {
        const auto previous = std::find_if(roots_.begin(), roots_.end(), [&](const auto& root) {
            return EqualPath(root.info.path, value);
        });
        if (previous != roots_.end()) next.push_back(std::move(*previous));
        else {
            RootState root;
            root.info.path = value;
            root.info.state = l10n::Get(l10n::StringId::NetworkIndexWaitingScan).c_str();
            next.push_back(std::move(root));
        }
    }
    roots_ = std::move(next);
    for (auto& root : roots_) RequestFullScan(root, Clock::now());
    ++generation_;
    crawl_cv_.notify_one();
    if (watch_wake_event_) SetEvent(watch_wake_event_);
    NotifyStatus();
}

void NetworkIndex::Start(HWND notify, UINT status_msg, UINT search_msg) {
    changes_.Open(NetworkDataDir());
    Stop();
    notify_ = notify;
    status_msg_ = status_msg;
    search_msg_ = search_msg;
    std::vector<std::wstring> configured;
    LoadConfiguration(configured);
    {
        std::lock_guard<std::mutex> lock(mu_);
        roots_.clear();
        for (const auto& path : configured) {
            RootState state;
            state.info.path = path;
            auto first = Shard::Open(ShardPath(path, 0), 0);
            auto second = Shard::Open(ShardPath(path, 1), 1);
            if (first && second) state.shard = first->modified >= second->modified ? first : second;
            else if (first) state.shard = std::move(first);
            else if (second) state.shard = std::move(second);
            else state.shard = Shard::Open(ShardPath(path));
            state.info.indexed_items = state.shard ? state.shard->count : 0;
            state.info.state = state.shard ? l10n::Get(l10n::StringId::NetworkIndexWaitingValidation).c_str() : l10n::Get(l10n::StringId::NetworkIndexWaitingScan).c_str();
            roots_.push_back(std::move(state));
        }
        ++generation_;
    }
    running_ = true;
    watch_wake_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    crawl_thread_ = std::thread([this] { CrawlLoop(); });
    watch_thread_ = std::thread([this] { WatchLoop(); });
    search_thread_ = std::thread([this] { SearchLoop(); });
}

void NetworkIndex::Stop() {
    {
        std::lock_guard lock(mu_);
        running_ = false;
        have_pending_search_ = false;
        ++latest_search_id_; // Invalidate the search that may already be scanning a shard.
    }
    if (watch_wake_event_) SetEvent(watch_wake_event_);
    crawl_cv_.notify_all();
    search_cv_.notify_all();
    if (crawl_thread_.joinable()) CancelSynchronousIo(crawl_thread_.native_handle());
    if (crawl_thread_.joinable()) crawl_thread_.join();
    if (watch_thread_.joinable()) watch_thread_.join();
    if (search_thread_.joinable()) search_thread_.join();
    changes_.Flush();
    if (watch_wake_event_) {
        CloseHandle(watch_wake_event_);
        watch_wake_event_ = nullptr;
    }
}

void NetworkIndex::NotifyStatus() const {
    if (notify_ && status_msg_) PostMessageW(notify_, status_msg_, 0, 0);
}

std::vector<NetworkRootInfo> NetworkIndex::Roots() const {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<NetworkRootInfo> result;
    result.reserve(roots_.size());
    for (const auto& root : roots_) result.push_back(root.info);
    return result;
}

bool NetworkIndex::AddRoot(const std::wstring& raw, std::wstring* error) {
    const std::wstring path = NormalizeNetworkRoot(raw);
    if (path.empty()) {
        SetError(error, l10n::Get(l10n::StringId::NetworkIndexChooseUnc).c_str());
        return false;
    }
    std::lock_guard<std::mutex> lock(mu_);
    if (!config_error_.empty()) {
        SetError(error, config_error_);
        return false;
    }
    if (std::any_of(roots_.begin(), roots_.end(), [&](const RootState& root) {
            return EqualPath(root.info.path, path);
        })) return true;
    std::vector<std::wstring> configured;
    configured.reserve(roots_.size() + 1);
    for (const auto& root : roots_) configured.push_back(root.info.path);
    configured.push_back(path);
    if (!SaveNetworkRoots(configured, error)) return false;
    RootState state;
    state.info.path = path;
    state.info.state = l10n::Get(l10n::StringId::NetworkIndexWaitingScan).c_str();
    roots_.push_back(std::move(state));
    ++generation_;
    crawl_cv_.notify_one();
    if (watch_wake_event_) SetEvent(watch_wake_event_);
    NotifyStatus();
    return true;
}

bool NetworkIndex::RemoveRoot(const std::wstring& raw, std::wstring* error) {
    const std::wstring path = NormalizeNetworkRoot(raw);
    std::lock_guard<std::mutex> lock(mu_);
    if (!config_error_.empty()) {
        SetError(error, config_error_);
        return false;
    }
    auto found = std::find_if(roots_.begin(), roots_.end(), [&](const RootState& root) {
        return EqualPath(root.info.path, path);
    });
    if (found == roots_.end()) return true;
    std::vector<std::wstring> configured;
    for (const auto& root : roots_)
        if (!EqualPath(root.info.path, path)) configured.push_back(root.info.path);
    if (!SaveNetworkRoots(configured, error)) return false;
    roots_.erase(found);
    DeleteFileW(ShardPath(path).c_str());
    DeleteFileW(ShardPath(path, 0).c_str());
    DeleteFileW(ShardPath(path, 1).c_str());
    ++generation_;
    crawl_cv_.notify_one();
    if (watch_wake_event_) SetEvent(watch_wake_event_);
    NotifyStatus();
    return true;
}

void NetworkIndex::Rebuild(const std::wstring& raw) {
    std::lock_guard<std::mutex> lock(mu_);
    const std::wstring path = raw.empty() ? L"" : NormalizeNetworkRoot(raw);
    for (auto& root : roots_) {
        if (path.empty() || EqualPath(root.info.path, path)) {
            RequestFullScan(root, Clock::now());
            root.info.state = l10n::Get(l10n::StringId::NetworkIndexWaitingRescan).c_str();
        }
    }
    crawl_cv_.notify_one();
    NotifyStatus();
}

bool NetworkIndex::RootStillCurrent(const std::wstring& path, uint64_t generation) const {
    std::lock_guard<std::mutex> lock(mu_);
    return running_ && generation == generation_ &&
           std::any_of(roots_.begin(), roots_.end(), [&](const RootState& root) {
               return EqualPath(root.info.path, path);
           });
}

void NetworkIndex::BuildRoot(const std::wstring& path, uint64_t generation, const ChangedPaths& paths) {
    auto abandon = [&] {
        if (!running_) return;
        std::lock_guard<std::mutex> lock(mu_);
        for (auto& root : roots_) {
            if (!EqualPath(root.info.path, path)) continue;
            root.info.building = false;
            root.info.state = l10n::Get(l10n::StringId::NetworkIndexWaitingRescan).c_str();
            RequestFullScan(root, Clock::now());
            break;
        }
    };
    std::shared_ptr<Shard> previous;
    {
        std::lock_guard<std::mutex> lock(mu_);
        for (auto& root : roots_) {
            if (!EqualPath(root.info.path, path)) continue;
            previous = root.shard;
            root.info.building = true;
            root.info.progress = 0;
            root.info.state = l10n::Get(l10n::StringId::NetworkIndexScanning).c_str();
            root.info.error.clear();
            break;
        }
    }
    NotifyStatus();

    const auto base = ShardPath(path);
    std::optional<ShardBuilder> builder(std::in_place, base);
    const bool patched = previous && !paths.empty() && builder->Valid() &&
                         previous->CopyWithChanges(*builder, *this, path, generation, paths);
    if (!patched && !paths.empty()) builder.emplace(base);
    std::vector<std::wstring> stack;
    if (!patched) stack.push_back(path);
    DWORD failure = builder->Valid() ? ERROR_SUCCESS : ERROR_WRITE_FAULT;
    bool root_accessible = true;
    uint64_t since_notify = 0;
    while (!stack.empty() && running_ && failure == ERROR_SUCCESS) {
        if (!RootStillCurrent(path, generation)) {
            abandon();
            return;
        }
        std::wstring directory = std::move(stack.back());
        stack.pop_back();
        const std::wstring pattern = LongPath(directory) + L"\\*";
        WIN32_FIND_DATAW find{};
        HANDLE handle = NetworkFindFirst(pattern.c_str(), &find, FIND_FIRST_EX_LARGE_FETCH);
        if (handle == INVALID_HANDLE_VALUE && GetLastError() == ERROR_INVALID_PARAMETER) {
            handle = NetworkFindFirst(pattern.c_str(), &find, 0);
        }
        if (handle == INVALID_HANDLE_VALUE) {
            const DWORD error = GetLastError();
            if (error == ERROR_FILE_NOT_FOUND || error == ERROR_NO_MORE_FILES) continue;
            failure = error == ERROR_SUCCESS ? ERROR_GEN_FAILURE : error;
            if (EqualPath(directory, path)) root_accessible = false;
            continue;
        }
        do {
            if (wcscmp(find.cFileName, L".") == 0 || wcscmp(find.cFileName, L"..") == 0)
                continue;
            std::wstring full = directory + L"\\" + find.cFileName;
            if (!builder->Add(full, find)) {
                failure = ERROR_WRITE_FAULT;
                break;
            }
            if ((find.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
                !(find.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) stack.push_back(std::move(full));
            if (++since_notify >= 2048) {
                since_notify = 0;
                std::lock_guard<std::mutex> lock(mu_);
                for (auto& root : roots_) {
                    if (!EqualPath(root.info.path, path)) continue;
                    root.info.indexed_items = builder->Count();
                    root.info.state = l10n::Format(l10n::StringId::NetworkIndexFoundCountFormat, static_cast<unsigned long long>(builder->Count()));
                    break;
                }
                NotifyStatus();
            }
        } while (NetworkFindNext(handle, &find));
        if (failure == ERROR_SUCCESS) {
            const DWORD error = GetLastError();
            if (error != ERROR_NO_MORE_FILES)
                failure = error == ERROR_SUCCESS ? ERROR_GEN_FAILURE : error;
        }
        NetworkFindClose(handle);
    }
    if (!running_) return;
    if (!RootStillCurrent(path, generation)) {
        abandon();
        return;
    }

    const int next_slot = previous && previous->slot == 0 ? 1 : 0;
    const std::wstring publish_path = ShardPath(path, next_slot);
    const std::wstring temp = publish_path.empty() ? L"" : publish_path + L".tmp";
    std::shared_ptr<Shard> shard;
    if (failure == ERROR_SUCCESS && !temp.empty() && builder->Write(temp))
        shard = Shard::Open(temp, next_slot);
    if (failure == ERROR_SUCCESS && !shard) failure = ERROR_WRITE_FAULT;

    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!running_ || generation != generation_) {
            if (!temp.empty()) DeleteFileW(temp.c_str());
            for (auto& root : roots_) {
                if (!EqualPath(root.info.path, path)) continue;
                root.info.building = false;
                root.info.state = l10n::Get(l10n::StringId::NetworkIndexWaitingRescan).c_str();
                RequestFullScan(root, Clock::now());
                break;
            }
            return;
        }
        for (auto& root : roots_) {
            if (!EqualPath(root.info.path, path)) continue;
            if (failure == ERROR_SUCCESS && !MoveFileExW(temp.c_str(), publish_path.c_str(),
                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) failure = GetLastError();
            root.info.building = false;
            root.info.progress = failure == ERROR_SUCCESS ? 100 : 0;
            if (failure == ERROR_SUCCESS) {
                const auto old_shard = root.shard;
                root.shard = std::move(shard);
                root.info.online = true;
                root.info.indexed_items = root.shard ? root.shard->count : 0;
                root.info.state = l10n::Format(root.info.watching ? l10n::StringId::NetworkIndexWatchingCountFormat :
                    l10n::StringId::NetworkIndexSyncedCountFormat, static_cast<unsigned long long>(root.info.indexed_items));
                root.info.error.clear();
                root.retry_delay = {};
                if (!patched && !root.full_requested) root.full_due = Clock::now() +
                    (root.info.watching ? kWatchedReconcileInterval : kUnwatchedReconcileInterval);
                if (old_shard && old_shard->slot != root.shard->slot)
                    DeleteFileW(ShardPath(path, old_shard->slot).c_str());
                DeleteFileW(ShardPath(path).c_str());
            } else {
                root.info.online = root_accessible && root.shard != nullptr;
                if (!root.info.online) root.info.watching = false;
                root.info.indexed_items = root.shard ? root.shard->count : 0;
                root.info.state = root_accessible && root.shard
                    ? l10n::Get(l10n::StringId::NetworkIndexSyncFailedPreserved).c_str()
                    : root.shard ? l10n::Get(l10n::StringId::NetworkIndexOfflinePreserved).c_str() : l10n::Get(l10n::StringId::NetworkIndexUnavailable).c_str();
                root.info.error = Win32Message(failure);
                root.changed_paths.clear();
                root.retry_delay = root.retry_delay.count() == 0 ? kFirstRetry :
                    (std::min)(kMaxRetry, root.retry_delay * 2);
                if (!root.full_requested) root.full_due = Clock::now() + root.retry_delay;
            }
            break;
        }
    }
    if (failure != ERROR_SUCCESS && !temp.empty()) DeleteFileW(temp.c_str());
    NotifyStatus();
    if (watch_wake_event_ && (!patched || failure != ERROR_SUCCESS)) SetEvent(watch_wake_event_);
}

void NetworkIndex::CrawlLoop() {
    while (running_) {
        SeedPendingChanges();
        changes_.Flush(false);
        std::wstring path;
        ChangedPaths paths;
        uint64_t generation = 0;
        {
            std::unique_lock<std::mutex> lock(mu_);
            if (!running_) return;
            const auto now = Clock::now();
            auto earliest = Clock::time_point::max();
            RootState* next = nullptr;
            for (auto& root : roots_) {
                const auto due = root.changed_paths.empty() ? root.full_due :
                    (std::min)(root.full_due, root.batch_due);
                if (due >= earliest) continue;
                earliest = due;
                next = &root;
            }
            if (!next || earliest > now) {
                crawl_cv_.wait_until(lock, (std::min)(earliest, now + kCrawlWakeInterval));
                continue;
            }
            path = next->info.path;
            next->info.building = true;
            if (next->full_due <= now) {
                next->full_due = Clock::time_point::max();
                next->full_requested = false;
                next->changed_paths.clear();
            } else {
                paths.swap(next->changed_paths);
            }
            generation = generation_;
        }
        BuildRoot(path, generation, paths);
    }
}

void NetworkIndex::WatchLoop() {
    struct Watch {
        std::wstring path;
        HANDLE directory = INVALID_HANDLE_VALUE;
        HANDLE event = nullptr;
        OVERLAPPED overlapped{};
        bool pending = false;
        std::vector<uint8_t> buffer = std::vector<uint8_t>(32 * 1024);

        Watch() = default;
        Watch(const Watch&) = delete;
        Watch& operator=(const Watch&) = delete;
        bool Arm() {
            ResetEvent(event);
            overlapped = {};
            overlapped.hEvent = event;
            pending = ReadDirectoryChangesW(directory, buffer.data(),
                static_cast<DWORD>(buffer.size()), TRUE,
                FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE,
                nullptr, &overlapped, nullptr) != FALSE;
            return pending;
        }
        ~Watch() {
            if (pending) {
                CancelIoEx(directory, &overlapped);
                DWORD transferred = 0;
                GetOverlappedResult(directory, &overlapped, &transferred, TRUE);
            }
            if (directory != INVALID_HANDLE_VALUE) CloseHandle(directory);
            if (event) CloseHandle(event);
        }
    };

    if (!watch_wake_event_) return;
    std::vector<std::unique_ptr<Watch>> watches;
    bool refresh = true;
    while (running_) {
        const auto has_watch = [&](const std::wstring& path) {
            return std::any_of(watches.begin(), watches.end(), [&](const auto& watch) {
                return EqualPath(watch->path, path);
            });
        };
        if (refresh) {
            std::vector<std::wstring> paths;
            {
                std::lock_guard<std::mutex> lock(mu_);
                for (const auto& root : roots_) {
                    if (root.info.online && paths.size() + 1 < MAXIMUM_WAIT_OBJECTS)
                        paths.push_back(root.info.path);
                }
            }
            std::erase_if(watches, [&](const auto& watch) {
                return std::none_of(paths.begin(), paths.end(), [&](const auto& path) {
                    return EqualPath(watch->path, path);
                });
            });
            for (const auto& path : paths) {
                if (!running_) return;
                if (has_watch(path)) continue;
                auto watch = std::make_unique<Watch>();
                watch->path = path;
                watch->directory = CreateFileW(LongPath(path).c_str(), FILE_LIST_DIRECTORY,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                    FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
                if (watch->directory == INVALID_HANDLE_VALUE) continue;
                watch->event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
                if (watch->event && watch->Arm()) watches.push_back(std::move(watch));
            }
            bool reconcile = false;
            {
                std::lock_guard<std::mutex> lock(mu_);
                for (auto& root : roots_) {
                    const bool watching = root.info.online && has_watch(root.info.path);
                    if (watching && !root.info.watching) {
                        // The preceding scan ran without this handle and may have missed changes.
                        RequestFullScan(root, Clock::now() + kWatchBatchInterval);
                        reconcile = true;
                    }
                    root.info.watching = watching;
                    if (root.info.watching && !root.info.building && root.info.error.empty())
                        root.info.state = l10n::Format(l10n::StringId::NetworkIndexWatchingCountFormat,
                            static_cast<unsigned long long>(root.info.indexed_items));
                }
            }
            if (reconcile) crawl_cv_.notify_one();
            NotifyStatus();
        }
        std::vector<HANDLE> events{watch_wake_event_};
        for (const auto& watch : watches) events.push_back(watch->event);
#ifdef PULSE_NETWORK_INDEX_TESTING
        if (testing::network_hooks && testing::network_hooks->before_watch_wait)
            testing::network_hooks->before_watch_wait(events);
#endif
        const DWORD wait = WaitForMultipleObjects(static_cast<DWORD>(events.size()), events.data(),
                                                  FALSE, INFINITE);
        if (!running_ || wait >= WAIT_OBJECT_0 + events.size()) return;
        refresh = wait == WAIT_OBJECT_0;
        for (auto it = watches.begin(); it != watches.end();) {
            auto& watch = **it;
            if (WaitForSingleObject(watch.event, 0) != WAIT_OBJECT_0) {
                ++it;
                continue;
            }
            DWORD bytes = 0;
            const bool completed = GetOverlappedResult(watch.directory, &watch.overlapped, &bytes, FALSE) != FALSE;
            const DWORD error = completed ? ERROR_SUCCESS : GetLastError();
            watch.pending = false;
            ChangedPaths paths;
            const bool valid = completed && bytes && ObserveChanges(watch.path, watch.buffer.data(), bytes, paths);
            // Windows buffers changes between reads while this directory handle stays open.
            const bool watching = (completed || error == ERROR_NOTIFY_ENUM_DIR) && watch.Arm();
            const bool gap = !valid || !watching;
            if (gap) changes_.Gap();
            QueueWatchChanges(watch.path, std::move(paths), gap, watching);
            if (watching) ++it;
            else it = watches.erase(it);
        }
    }
}

void NetworkIndex::SearchAsync(const Query& query, uint32_t id) {
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!running_) return;
        pending_query_ = query;
        pending_id_ = id;
        have_pending_search_ = true;
        latest_search_id_ = id;
    }
    search_cv_.notify_one();
}

void NetworkIndex::SearchLoop() {
    while (running_) {
        Query query;
        uint32_t id = 0;
        std::vector<std::pair<NetworkRootInfo, std::shared_ptr<Shard>>> roots;
        std::vector<std::shared_ptr<Shard>> shards;
        {
            std::unique_lock<std::mutex> lock(mu_);
            search_cv_.wait(lock, [this] { return !running_ || have_pending_search_; });
            if (!running_) return;
            query = pending_query_;
            id = pending_id_;
            have_pending_search_ = false;
            roots.reserve(roots_.size());
            for (const auto& root : roots_) {
                auto info = root.info;
                if (info.online && (root.full_requested || !root.changed_paths.empty())) info.building = true;
                roots.emplace_back(std::move(info), root.shard);
            }
        }
        SearchResult result;
        const CompiledQuery compiled = ParseQuery(query.needle);
        const auto& prefix = query.path_prefix.empty() ? compiled.path_prefix : query.path_prefix;
        for (const auto& [info, shard] : roots) {
            if (!StartsWithPath(info.path, prefix) && !StartsWithPath(prefix, info.path))
                continue;
            if (info.building || !info.online || !shard || !info.error.empty()) {
                result.incomplete = true;
                if (!result.error) {
                    result.error = info.building ? ERROR_NOT_READY :
                        !info.online ? ERROR_NETWORK_UNREACHABLE :
                        !shard ? ERROR_NOT_READY : ERROR_READ_FAULT;
                }
            }
            if (info.online && shard) shards.push_back(shard);
        }
        struct Candidate {
            const Shard* shard = nullptr;
            const NetworkRecord* record = nullptr;
            size_t shard_order = 0;
            size_t record_order = 0;
            int score = 0;
        };
        auto name_of = [](const Candidate& candidate) {
            const auto& record = *candidate.record;
            return std::wstring_view(candidate.shard->pool + record.path_off + record.name_off,
                                     record.name_len);
        };
        auto path_of = [](const Candidate& candidate) {
            const auto& record = *candidate.record;
            return std::wstring_view(candidate.shard->pool + record.path_off, record.path_len);
        };
        auto better = [&](const Candidate& a, const Candidate& b) {
            if (query.rank && a.score != b.score) return a.score > b.score;
            const int comparison = query.rank ? 0 : CompareSearchOrder(
                name_of(a), (a.record->flags & kRecordDirectory) != 0, a.record->size, a.record->mtime,
                name_of(b), (b.record->flags & kRecordDirectory) != 0, b.record->size, b.record->mtime,
                query.sort, query.sort_desc);
            if (comparison) return comparison < 0;
            if (a.shard_order != b.shard_order) return a.shard_order < b.shard_order;
            return a.record_order < b.record_order;
        };
        const size_t wanted = query.offset > SIZE_MAX - query.limit
            ? SIZE_MAX : query.offset + query.limit;
        std::priority_queue<Candidate, std::vector<Candidate>, decltype(better)> top(better);
        std::vector<Candidate> in_order;
        if (!query.rank && query.sort == ResultSort::Index)
            in_order.reserve((std::min)(wanted, static_cast<size_t>(4096)));
        size_t total = 0;
        for (size_t shard_index = 0; shard_index < shards.size(); ++shard_index) {
            const auto& shard = shards[shard_index];
            for (size_t i = 0; i < shard->count; ++i) {
                if ((i & 4095u) == 0 && latest_search_id_.load() != id) break;
                const auto& record = shard->records[i];
                const std::wstring_view path(shard->pool + record.path_off, record.path_len);
                if (!StartsWithPath(path, prefix)) continue;
                const std::wstring_view name(path.data() + record.name_off, record.name_len);
                if (!MatchNetworkRecord(record, path, name, compiled, query.folders_only)) continue;
                Candidate candidate{shard.get(), &record, shard_index, i,
                    query.rank ? RankName(name.data(), static_cast<uint32_t>(name.size()),
                                          (record.flags & kRecordDirectory) != 0, compiled) : 0};
                ++total;
                if (!query.rank && query.sort == ResultSort::Index) {
                    if (total > query.offset && in_order.size() < query.limit)
                        in_order.push_back(candidate);
                } else if (wanted) {
                    if (top.size() < wanted) top.push(candidate);
                    else if (better(candidate, top.top())) {
                        top.pop();
                        top.push(candidate);
                    }
                }
            }
            if (latest_search_id_.load() != id) break;
        }
        if (latest_search_id_.load() != id) continue;
        result.total = total;
        std::vector<Candidate> selected;
        if (!query.rank && query.sort == ResultSort::Index) {
            selected = std::move(in_order);
        } else {
            std::vector<Candidate> ranked;
            ranked.reserve(top.size());
            while (!top.empty()) {
                ranked.push_back(top.top());
                top.pop();
            }
            std::sort(ranked.begin(), ranked.end(), better);
            const size_t begin = (std::min)(query.offset, ranked.size());
            const size_t end = (std::min)(ranked.size(), begin + query.limit);
            selected.reserve(end - begin);
            for (size_t i = begin; i < end; ++i) selected.push_back(ranked[i]);
        }
        result.hits.reserve(selected.size());
        for (const auto& candidate : selected) {
            Hit hit;
            hit.path.assign(path_of(candidate));
            hit.name.assign(name_of(candidate));
            hit.is_dir = (candidate.record->flags & kRecordDirectory) != 0;
            hit.size = candidate.record->size;
            hit.mtime = candidate.record->mtime;
            result.hits.push_back(std::move(hit));
        }
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (latest_search_id_.load() != id) continue;
            result_id_ = id;
            result_ = std::move(result);
        }
        if (notify_ && search_msg_) PostMessageW(notify_, search_msg_, id, 0);
    }
}

bool NetworkIndex::TakeResult(uint32_t id, SearchResult& result) {
    std::lock_guard<std::mutex> lock(mu_);
    if (result_id_ != id) return false;
    result = std::move(result_);
    result_id_ = 0;
    return true;
}

} // namespace pulse::index

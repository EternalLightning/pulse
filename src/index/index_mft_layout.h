// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.

#pragma once
#include "index_mft_record.h"
#include <cstddef>
#include <span>
#include <string_view>
#include <vector>

namespace pulse::index::mft {

// All offsets are relative to the containing record. Restrict every child
// chain to this file, even when more files follow in the same output buffer.
using LayoutBytes = std::span<const BYTE>;

template<class T>
const T* LayoutAt(LayoutBytes bytes, size_t offset, size_t needed = sizeof(T)) {
    if (offset > bytes.size() || needed > bytes.size() - offset ||
        reinterpret_cast<uintptr_t>(bytes.data() + offset) % alignof(T)) return nullptr;
    return reinterpret_cast<const T*>(bytes.data() + offset);
}

inline bool ReadLayoutFile(LayoutBytes bytes, const FILE_LAYOUT_ENTRY& entry,
                           MftFile& file, bool& needs_record) {
    if (entry.Version != 1 || entry.ExtraInfoOffset < sizeof(entry) ||
        entry.ExtraInfoOffset == entry.FirstNameOffset || entry.ExtraInfoOffset == entry.FirstStreamOffset ||
        (entry.FirstNameOffset && entry.FirstNameOffset == entry.FirstStreamOffset)) return false;
    const auto region = [&](DWORD start) {
        size_t end = bytes.size();
        for (const auto next : {entry.ExtraInfoOffset, entry.FirstNameOffset, entry.FirstStreamOffset}) {
            if (next > start && next < end) end = next;
        }
        return bytes.first(end);
    };
    // Before RS5 ExtraInfoLength was reserved and zero. The base through Usn
    // is present on those versions too.
    const size_t info_length = entry.ExtraInfoLength ? entry.ExtraInfoLength :
        offsetof(FILE_LAYOUT_INFO_ENTRY, Usn) + sizeof(USN);
    const auto* info = LayoutAt<FILE_LAYOUT_INFO_ENTRY>(region(entry.ExtraInfoOffset), entry.ExtraInfoOffset, info_length);
    if (!info || info_length < sizeof(info->BasicInformation)) return false;
    file.frn = entry.FileReferenceNumber;
    file.is_dir = (entry.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    file.mtime = static_cast<uint64_t>(info->BasicInformation.LastWriteTime.QuadPart);

    size_t offset = entry.FirstNameOffset;
    const auto names = region(entry.FirstNameOffset);
    int best_rank = 3;
    while (offset) {
        constexpr size_t header = offsetof(FILE_LAYOUT_NAME_ENTRY, FileName);
        const auto* name = LayoutAt<FILE_LAYOUT_NAME_ENTRY>(names, offset, header);
        if (offset < sizeof(entry) || !name || !name->FileNameLength ||
            name->FileNameLength % sizeof(wchar_t) || name->FileNameLength > 255 * sizeof(wchar_t) ||
            name->FileNameLength > names.size() - offset - header) return false;
        const std::wstring_view text(name->FileName, name->FileNameLength / sizeof(wchar_t));
        if (text.find(L'\0') != text.npos) return false;
        const bool primary = (name->Flags & FILE_LAYOUT_NAME_ENTRY_PRIMARY) != 0;
        const bool dos = (name->Flags & FILE_LAYOUT_NAME_ENTRY_DOS) != 0;
        const int rank = primary ? 0 : dos ? 2 : 1;
        if (rank < best_rank) {
            file.name.assign(text);
            file.parent = name->ParentFileReferenceNumber;
            file.name_type = static_cast<uint8_t>((primary ? 1 : 0) | (dos ? 2 : 0));
            best_rank = rank;
        }
        if (!name->NextNameOffset) break;
        if (name->NextNameOffset < header + name->FileNameLength) return false;
        offset += name->NextNameOffset;
    }

    bool have_data = false;
    offset = entry.FirstStreamOffset;
    const auto streams = region(entry.FirstStreamOffset);
    while (offset) {
        constexpr size_t header = offsetof(STREAM_LAYOUT_ENTRY, StreamIdentifier);
        const auto* stream = LayoutAt<STREAM_LAYOUT_ENTRY>(streams, offset, header);
        if (offset < sizeof(entry) || !stream || stream->Version != 2 ||
            stream->StreamIdentifierLength % sizeof(wchar_t) ||
            stream->StreamIdentifierLength > streams.size() - offset - header) return false;
        const std::wstring_view id(stream->StreamIdentifier, stream->StreamIdentifierLength / sizeof(wchar_t));
        if (id.find(L'\0') != id.npos) return false;
        if (stream->AttributeTypeCode == kAttrData && (id.empty() || id == L"::$DATA")) {
            if (have_data || stream->EndOfFile.QuadPart < 0) return false;
            have_data = true;
            file.size = static_cast<uint64_t>(stream->EndOfFile.QuadPart);
        }
        if (!stream->NextStreamOffset) break;
        if (stream->NextStreamOffset < header + stream->StreamIdentifierLength) return false;
        offset += stream->NextStreamOffset;
    }
    // System files can lack a default data stream. Resolve ambiguous entries
    // individually rather than inventing a zero length or dropping a name.
    needs_record = file.name.empty() || (!file.is_dir && !have_data);
    return true;
}

inline MftReadStatus EnumerateLayout(HANDLE volume, const MftReadIo* io, const auto& stopped,
                                     const auto& logical_record, const auto& accept) {
    QUERY_FILE_LAYOUT_INPUT request{};
    request.Flags = QUERY_FILE_LAYOUT_RESTART | QUERY_FILE_LAYOUT_INCLUDE_NAMES |
        QUERY_FILE_LAYOUT_INCLUDE_EXTRA_INFO | QUERY_FILE_LAYOUT_INCLUDE_STREAMS |
        QUERY_FILE_LAYOUT_INCLUDE_STREAMS_WITH_NO_CLUSTERS_ALLOCATED;
    constexpr DWORD capacity = 1024 * 1024;
    std::vector<BYTE> buffer(capacity);
    uint64_t previous = 0;
    bool first = true;
    while (!stopped()) {
        DWORD bytes = 0;
        DWORD error = ERROR_SUCCESS;
        if (io) error = io->layout(request, buffer.data(), capacity, bytes);
        else if (!DeviceIoControl(volume, FSCTL_QUERY_FILE_LAYOUT, &request, sizeof(request),
                                  buffer.data(), capacity, &bytes, nullptr)) error = GetLastError();
        if (stopped()) return MftReadStatus::Cancelled;
        if (error == ERROR_HANDLE_EOF) return MftReadStatus::Complete;
        if (error || bytes > capacity) return MftReadStatus::Failed;
        request.Flags &= ~QUERY_FILE_LAYOUT_RESTART;
        const LayoutBytes page(buffer.data(), bytes);
        const auto* header = LayoutAt<QUERY_FILE_LAYOUT_OUTPUT>(page, 0);
        if (!header || !header->FileEntryCount || header->FirstFileOffset < sizeof(*header) ||
            !(header->Flags & QUERY_FILE_LAYOUT_SINGLE_INSTANCED)) return MftReadStatus::Failed;
        size_t offset = header->FirstFileOffset;
        for (DWORD i = 0; i < header->FileEntryCount; ++i) {
            if (stopped()) return MftReadStatus::Cancelled;
            const auto* entry = LayoutAt<FILE_LAYOUT_ENTRY>(page, offset);
            if (!entry || (entry->NextFileOffset == 0) != (i + 1 == header->FileEntryCount))
                return MftReadStatus::Failed;
            const size_t length = entry->NextFileOffset ? entry->NextFileOffset : bytes - offset;
            if (length < sizeof(*entry) || length > bytes - offset) return MftReadStatus::Failed;
            // Only use the fast path for forward progress in MFT ordinal order.
            const uint64_t ordinal = entry->FileReferenceNumber & 0xFFFFFFFFFFFFULL;
            if (!first && ordinal <= previous) return MftReadStatus::Failed;
            first = false;
            previous = ordinal;
            MftFile file;
            bool needs_record = false;
            if (!ReadLayoutFile(page.subspan(offset, length), *entry, file, needs_record))
                return MftReadStatus::Failed;
            if (needs_record) {
                file = {};
                uint64_t index = 0;
                if (!logical_record(ordinal, index, file) || index != ordinal ||
                    file.frn != entry->FileReferenceNumber) return MftReadStatus::Failed;
            }
            const auto status = accept(std::move(file));
            if (status != MftReadStatus::Complete) return status;
            offset += length;
        }
    }
    return MftReadStatus::Cancelled;
}

} // namespace pulse::index::mft

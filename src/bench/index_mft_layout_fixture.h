// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.

#pragma once
#include "../index/index_mft.h"
#include <algorithm>
#include <cstring>

namespace pulse::index {

inline void MftLayoutFixture(MftReadIo io, const auto& check) {
    struct Name {
        FILE_LAYOUT_NAME_ENTRY entry;
        wchar_t space[8];
    };
    struct Stream {
        STREAM_LAYOUT_ENTRY entry;
        wchar_t space[16];
    };
    struct File {
        FILE_LAYOUT_ENTRY entry;
        FILE_LAYOUT_INFO_ENTRY info;
        Name short_name;
        Name long_name;
        Stream alternate;
        Stream data;
    };
    constexpr DWORD per_page = 2048;
    constexpr DWORD page_bytes = sizeof(QUERY_FILE_LAYOUT_OUTPUT) + per_page * sizeof(File);
    static_assert(page_bytes <= 1024 * 1024);
    std::atomic<bool> running{true};
    unsigned pages = 0, reads = 0, resets = 0, emitted = 0;
    bool valid = true;
    enum class Mode { Normal, Unsupported, ReadFailure, Truncated, Stalled, InvalidName, InvalidStream, Overlap,
                      CountMismatch, MissingStream, CancelRequest, CancelEmit, Cap };
    Mode mode = Mode::Normal;
    const auto logical = io.record;
    io.record = [&](auto ordinal, auto& output, auto capacity, auto& bytes) {
        ++reads;
        return logical(ordinal, output, capacity, bytes);
    };
    io.layout = [&](const QUERY_FILE_LAYOUT_INPUT& request, BYTE* buffer, DWORD capacity, DWORD& bytes) -> DWORD {
        constexpr DWORD flags = QUERY_FILE_LAYOUT_INCLUDE_NAMES | QUERY_FILE_LAYOUT_INCLUDE_EXTRA_INFO |
            QUERY_FILE_LAYOUT_INCLUDE_STREAMS | QUERY_FILE_LAYOUT_INCLUDE_STREAMS_WITH_NO_CLUSTERS_ALLOCATED;
        valid &= request.Flags == (flags | (pages ? 0 : QUERY_FILE_LAYOUT_RESTART)) &&
            !request.FilterEntryCount && request.FilterType == QUERY_FILE_LAYOUT_FILTER_TYPE_NONE;
        ++pages;
        if (mode == Mode::Unsupported) return ERROR_INVALID_FUNCTION;
        if (pages > 2) return ERROR_HANDLE_EOF;
        if (capacity < page_bytes) return ERROR_INSUFFICIENT_BUFFER;
        bytes = page_bytes;
        std::fill_n(buffer, bytes, BYTE{});
        auto* header = reinterpret_cast<QUERY_FILE_LAYOUT_OUTPUT*>(buffer);
        header->Flags = QUERY_FILE_LAYOUT_SINGLE_INSTANCED;
        header->FileEntryCount = per_page;
        header->FirstFileOffset = sizeof(*header);
        auto* files = reinterpret_cast<File*>(buffer + sizeof(*header));
        for (DWORD i = 0; i < per_page; ++i) {
            const DWORD id = (pages - 1) * per_page + i + 1;
            File& file = files[i];
            auto& entry = file.entry;
            entry.Version = 1;
            entry.FileReferenceNumber = (1ULL << 48) | id;
            entry.NextFileOffset = i + 1 == per_page ? 0 : sizeof(File);
            entry.FirstNameOffset = offsetof(File, short_name);
            entry.ExtraInfoOffset = offsetof(File, info);
            entry.ExtraInfoLength = sizeof(file.info);
            file.info.BasicInformation.LastWriteTime.QuadPart = 1000000 + id;
            auto& dos = file.short_name.entry;
            dos.Flags = FILE_LAYOUT_NAME_ENTRY_DOS;
            dos.NextNameOffset = sizeof(Name);
            dos.FileNameLength = 2;
            dos.FileName[0] = L'S';
            auto& name = file.long_name.entry;
            name.Flags = FILE_LAYOUT_NAME_ENTRY_PRIMARY;
            name.ParentFileReferenceNumber = 5;
            name.FileNameLength = 8;
            std::memcpy(name.FileName, L"long", 8);
            if (id == 5) {
                entry.FileAttributes = FILE_ATTRIBUTE_DIRECTORY;
                continue;
            }
            entry.FirstStreamOffset = offsetof(File, alternate);
            auto& ads = file.alternate.entry;
            ads.Version = 2;
            ads.AttributeTypeCode = 0x80;
            ads.NextStreamOffset = sizeof(Stream);
            ads.EndOfFile.QuadPart = 999;
            ads.StreamIdentifierLength = 16;
            std::memcpy(ads.StreamIdentifier, L":a:$DATA", 16);
            auto& data = file.data.entry;
            data.Version = 2;
            data.AttributeTypeCode = 0x80;
            data.EndOfFile.QuadPart = id - 1;
            if (id % 2) {
                data.StreamIdentifierLength = 14;
                std::memcpy(data.StreamIdentifier, L"::$DATA", 14);
            }
        }
        if (pages == 1 && mode == Mode::MissingStream) files[0].entry.FirstStreamOffset = 0;
        if (pages == 2) {
            if (mode == Mode::ReadFailure) return ERROR_READ_FAULT;
            if (mode == Mode::Truncated) bytes -= sizeof(Stream);
            if (mode == Mode::Stalled) files[0].entry.FileReferenceNumber = 1;
            if (mode == Mode::InvalidName) files[0].long_name.entry.FileNameLength = 7;
            if (mode == Mode::InvalidStream) files[0].alternate.entry.NextStreamOffset = sizeof(File);
            if (mode == Mode::Overlap) files[0].entry.ExtraInfoLength += 8;
            if (mode == Mode::CountMismatch) --header->FileEntryCount;
            if (mode == Mode::CancelRequest) running = false;
        }
        return ERROR_SUCCESS;
    };
    auto scan = [&](Mode test) {
        mode = test;
        running = valid = true;
        pages = reads = resets = emitted = 0;
        return EnumerateMft(INVALID_HANDLE_VALUE, &running, {}, [&](MftFile&& file) {
            ++emitted;
            if (mode == Mode::CancelEmit) running = false;
            if (mode == Mode::Cap) return false;
            if (resets || mode == Mode::Unsupported) valid &= file.name == (emitted == 1 ? L"y" : L"x");
            else if (mode == Mode::MissingStream && emitted == 1) valid &= file.name == L"x";
            else valid &= file.frn == ((1ULL << 48) | emitted) && file.parent == 5 &&
                file.name == L"long" && file.name_type == 1 && file.mtime == 1000000 + emitted &&
                file.is_dir == (emitted == 5) && file.size == (emitted == 5 ? 0 : emitted - 1);
            return true;
        }, [&] { ++resets; emitted = 0; }, &io);
    };
    check(scan(Mode::Normal) == MftReadStatus::Complete && valid && emitted == 4096 &&
          pages == 3 && !reads && !resets, "4096 files use two layout pages plus EOF, preserving FRN, name, time and unnamed data size");
    check(scan(Mode::MissingStream) == MftReadStatus::Complete && valid && emitted == 4096 &&
          reads == 1 && !resets, "ambiguous layout metadata is resolved by exact logical record");
    check(scan(Mode::Unsupported) == MftReadStatus::Complete && valid && emitted == 2 &&
          pages == 1 && reads == 3 && !resets, "unsupported layout query uses logical records");
    const auto retry = [&](Mode failure, const char* label) {
        check(scan(failure) == MftReadStatus::Complete && valid && pages == 2 && reads == 3 &&
              emitted == 2 && resets == 1, label);
    };
    retry(Mode::ReadFailure, "second layout read failure discards the prefix before logical retry");
    retry(Mode::Truncated, "truncated final stream discards the prefix before logical retry");
    retry(Mode::Stalled, "repeated layout ordinal triggers logical retry");
    retry(Mode::InvalidName, "odd UTF-16 layout length triggers logical retry");
    retry(Mode::InvalidStream, "stream offset outside the file triggers logical retry");
    retry(Mode::Overlap, "layout metadata overlapping the name triggers logical retry");
    retry(Mode::CountMismatch, "layout count and chain disagreement triggers logical retry");
    check(scan(Mode::CancelRequest) == MftReadStatus::Cancelled && emitted == per_page &&
          pages == 2 && !reads && !resets, "cancelling a layout request discards its page without fallback");
    check(scan(Mode::CancelEmit) == MftReadStatus::Cancelled && emitted == 1 &&
          pages == 1 && !reads && !resets, "cancelling inside a layout page stops before its next file");
    check(scan(Mode::Cap) == MftReadStatus::Capped && emitted == 1 &&
          pages == 1 && !reads && !resets, "layout cap never triggers fallback or another request");
}

} // namespace pulse::index

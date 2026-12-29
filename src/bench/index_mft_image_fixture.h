// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once
#include "../index/index_mft_record.h"

namespace pulse::index::mft_image {
using namespace pulse::index::mft;

// Only synthetic disk images exercise physical run mapping. Production asks NTFS
// for complete logical records and never seeks on the mounted volume.
struct ImageIo {
    std::function<bool(NTFS_VOLUME_DATA_BUFFER&)> query;
    std::function<bool(uint64_t, void*, DWORD)> read;
};

bool ReadAt(HANDLE h, uint64_t off, void* buf, DWORD len) {
    if (off > static_cast<uint64_t>((std::numeric_limits<LONGLONG>::max)())) return false;
    LARGE_INTEGER li;
    li.QuadPart = static_cast<LONGLONG>(off);
    if (!SetFilePointerEx(h, li, nullptr, FILE_BEGIN)) return false;
    DWORD got = 0;
    return ReadFile(h, buf, len, &got, nullptr) && got == len;
}

int64_t ReadLe(const BYTE* p, int n, bool sign) {
    uint64_t v = 0;
    for (int i = 0; i < n; ++i) v |= static_cast<uint64_t>(p[i]) << (8 * i);
    if (sign && n > 0 && n < 8 && (p[n - 1] & 0x80)) v |= ~0ull << (8 * n);
    return static_cast<int64_t>(v);
}

bool CheckedAdd(uint64_t a, uint64_t b, uint64_t& result) {
    if (b > (std::numeric_limits<uint64_t>::max)() - a) return false;
    result = a + b;
    return true;
}

bool CheckedMultiply(uint64_t a, uint64_t b, uint64_t& result) {
    if (a != 0 && b > (std::numeric_limits<uint64_t>::max)() / a) return false;
    result = a * b;
    return true;
}

struct Run {
    uint64_t lcn = 0;
    uint64_t clusters = 0;
    bool sparse = false;
};

bool DecodeRuns(const BYTE* p, const BYTE* end, std::vector<Run>& out) {
    int64_t lcn = 0;
    while (p < end && *p != 0) {
        const int len_n = *p & 0x0F;
        const int off_n = (*p >> 4) & 0x0F;
        ++p;
        if (len_n == 0 || len_n > 8 || off_n > 8 ||
            static_cast<size_t>(end - p) < static_cast<size_t>(len_n + off_n))
            return false;
        const uint64_t clusters = static_cast<uint64_t>(ReadLe(p, len_n, false));
        p += len_n;
        Run r;
        r.clusters = clusters;
        if (off_n == 0) {
            r.sparse = true;
        } else {
            const int64_t delta = ReadLe(p, off_n, true);
            if ((delta > 0 && lcn > (std::numeric_limits<int64_t>::max)() - delta) ||
                (delta < 0 && lcn < (std::numeric_limits<int64_t>::min)() - delta))
                return false;
            lcn += delta;
            if (lcn < 0) return false;
            r.lcn = static_cast<uint64_t>(lcn);
            p += off_n;
        }
        if (r.clusters) out.push_back(r);
    }
    return p < end && *p == 0;
}

bool ApplyUsa(BYTE* rec, uint32_t rec_size, uint32_t sector) {
    if (rec_size < sizeof(FileRecord) || sector < 2) return false;
    auto* h = reinterpret_cast<FileRecord*>(rec);
    if (h->usa_off < sizeof(FileRecord) || h->usa_count < 1) return false;
    const uint32_t usa_bytes = static_cast<uint32_t>(h->usa_count) * 2;
    if (static_cast<uint32_t>(h->usa_off) + usa_bytes > rec_size) return false;
    auto* usa = reinterpret_cast<uint16_t*>(rec + h->usa_off);
    for (uint16_t i = 1; i < h->usa_count; ++i) {
        const uint64_t off = static_cast<uint64_t>(i) * sector - 2;
        if (off > rec_size || rec_size - static_cast<uint32_t>(off) < 2) return false;
        // A mismatched sequence word denotes a torn/corrupt record. Validate
        // every sector before replacing any of its protected trailing words.
        if (*reinterpret_cast<const uint16_t*>(rec + static_cast<uint32_t>(off)) != usa[0]) return false;
    }
    for (uint16_t i = 1; i < h->usa_count; ++i) {
        const uint32_t off = static_cast<uint32_t>(i) * sector - 2;
        *reinterpret_cast<uint16_t*>(rec + off) = usa[i];
    }
    return true;
}

bool ParseMftRecord0Runs(BYTE* rec, uint32_t rec_size, uint32_t sector,
                         std::vector<Run>& runs) {
    if (rec_size < sizeof(FileRecord)) return false;
    auto* hdr = reinterpret_cast<FileRecord*>(rec);
    if (hdr->magic != 0x454C4946) return false;
    if (!ApplyUsa(rec, rec_size, sector)) return false;
    if (hdr->bytes_used > rec_size || hdr->attr_off < sizeof(FileRecord) ||
        hdr->attr_off > hdr->bytes_used)
        return false;
    const BYTE* p = rec + hdr->attr_off;
    const BYTE* end = rec + hdr->bytes_used;
    while (static_cast<size_t>(end - p) >= sizeof(AttrHeader)) {
        auto* a = reinterpret_cast<const AttrHeader*>(p);
        if (a->type == kAttrEnd || a->length < sizeof(AttrHeader)) break;
        if (a->length > static_cast<size_t>(end - p)) break;
        if (a->type == kAttrData && a->name_len == 0 && a->non_resident) {
            if (a->length < sizeof(AttrHeader) + sizeof(AttrNonResident)) return false;
            auto* nr = reinterpret_cast<const AttrNonResident*>(p + sizeof(AttrHeader));
            if (nr->start_vcn != 0) return false;
            const uint32_t min_pairs_off = sizeof(AttrHeader) + sizeof(AttrNonResident);
            if (nr->pairs_off < min_pairs_off || nr->pairs_off >= a->length) return false;
            const BYTE* pairs = p + nr->pairs_off;
            return DecodeRuns(pairs, p + a->length, runs);
        }
        p += a->length;
    }
    return false;
}

MftReadStatus EnumerateImage(HANDLE image,
                  std::atomic<bool>* running,
                  const std::function<void(size_t)>& progress,
                  const std::function<bool(MftFile&&)>& emit,
                  const ImageIo& io) {
    NTFS_VOLUME_DATA_BUFFER vd{};
    if (!io.query(vd)) return MftReadStatus::Failed;
    const auto read = [&](uint64_t offset, void* buffer, DWORD bytes) {
        return io.read ? io.read(offset, buffer, bytes) : ReadAt(image, offset, buffer, bytes);
    };
    const uint32_t rec_size = vd.BytesPerFileRecordSegment;
    const uint32_t cluster = vd.BytesPerCluster;
    const uint32_t sector = vd.BytesPerSector;
    if (rec_size < 512 || rec_size > 4096 || cluster == 0 || sector == 0) return MftReadStatus::Failed;
    if (vd.MftStartLcn.QuadPart < 0 || vd.MftValidDataLength.QuadPart < 0) return MftReadStatus::Failed;

    std::vector<BYTE> rec0(rec_size);
    uint64_t mft_off = 0;
    if (!CheckedMultiply(static_cast<uint64_t>(vd.MftStartLcn.QuadPart), cluster, mft_off))
        return MftReadStatus::Failed;
    if (!read(mft_off, rec0.data(), rec_size)) return MftReadStatus::Failed;

    std::vector<Run> runs;
    if (!ParseMftRecord0Runs(rec0.data(), rec_size, sector, runs) || runs.empty())
        return MftReadStatus::Failed;
    const uint64_t valid_bytes = static_cast<uint64_t>(vd.MftValidDataLength.QuadPart);
    if (!valid_bytes || valid_bytes % rec_size != 0) return MftReadStatus::Failed;
    uint64_t mapped_bytes = 0;
    for (const Run& run : runs) {
        uint64_t bytes = 0;
        if (!CheckedMultiply(run.clusters, cluster, bytes) ||
            !CheckedAdd(mapped_bytes, bytes, mapped_bytes))
            return MftReadStatus::Failed;
    }
    // An incomplete mapping cannot establish a baseline. Let the caller use
    // the system enumeration instead of guessing physical MFT continuity.
    if (mapped_bytes < valid_bytes) return MftReadStatus::Failed;

    // Read the MFT in large sequential blocks. The previous implementation
    // moved the volume file pointer and issued one ReadFile per record,
    // turning a multi-million-record scan into millions of kernel calls.
    constexpr DWORD kReadChunkBytes = 8u * 1024u * 1024u;
    const DWORD chunk_bytes = kReadChunkBytes - (kReadChunkBytes % rec_size);
    std::vector<BYTE> chunk(chunk_bytes);
    size_t count = 0;
    uint64_t file_off = 0;
    for (const Run& run : runs) {
        if (running && !running->load()) return MftReadStatus::Cancelled;
        if (file_off >= valid_bytes) break;
        if (run.sparse) {
            uint64_t run_bytes = 0;
            if (!CheckedMultiply(run.clusters, cluster, run_bytes) ||
                !CheckedAdd(file_off, run_bytes, file_off))
                return MftReadStatus::Failed;
            continue;
        }
        uint64_t disk = 0;
        uint64_t left = 0;
        if (!CheckedMultiply(run.lcn, cluster, disk) ||
            !CheckedMultiply(run.clusters, cluster, left))
            return MftReadStatus::Failed;
        left = (std::min)(left, valid_bytes - file_off);
        while (left >= rec_size) {
            if (running && !running->load()) return MftReadStatus::Cancelled;
            const uint64_t wanted = (std::min)(left, static_cast<uint64_t>(chunk_bytes));
            const DWORD bytes = static_cast<DWORD>(wanted - (wanted % rec_size));
            if (bytes < rec_size || !read(disk, chunk.data(), bytes))
                return running && !running->load() ? MftReadStatus::Cancelled : MftReadStatus::Failed;
            for (DWORD offset = 0; offset < bytes; offset += rec_size) {
                if (running && !running->load()) return MftReadStatus::Cancelled;
                uint64_t record_off = 0;
                if (!CheckedAdd(file_off, offset, record_off)) return MftReadStatus::Failed;
                const uint64_t index = record_off / rec_size;
                BYTE* record = chunk.data() + offset;
                if (reinterpret_cast<const FileRecord*>(record)->magic == 0) continue;
                MftFile file;
                if (!ApplyUsa(record, rec_size, sector) || !ParseRecord(record, rec_size, index, file))
                    return MftReadStatus::Failed;
                if (file.name.empty()) continue;
                ++count;
                if (progress && (count % 50000) == 0) progress(count);
                if (!emit(std::move(file)))
                    return running && !running->load() ? MftReadStatus::Cancelled : MftReadStatus::Capped;
            }
            if (!CheckedAdd(disk, bytes, disk) ||
                !CheckedAdd(file_off, bytes, file_off))
                return MftReadStatus::Failed;
            left -= bytes;
        }
        if (left && !CheckedAdd(file_off, left, file_off)) return MftReadStatus::Failed;
    }
    if (running && !running->load()) return MftReadStatus::Cancelled;
    return count > 0 ? MftReadStatus::Complete : MftReadStatus::Failed;
}

} // namespace pulse::index::mft_image

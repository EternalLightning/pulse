// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "index_mft_layout.h"
#include <cstddef>
#include <cstring>
#include <vector>

namespace pulse::index {
namespace mft {

const BYTE* AttrValue(const BYTE* attr, uint32_t& len) {
    auto* h = reinterpret_cast<const AttrHeader*>(attr);
    if (h->non_resident ||
        h->length < sizeof(AttrHeader) + sizeof(AttrResident)) {
        len = 0;
        return nullptr;
    }
    auto* r = reinterpret_cast<const AttrResident*>(attr + sizeof(AttrHeader));
    len = r->value_len;
    const uint32_t min_off = sizeof(AttrHeader) + sizeof(AttrResident);
    if (r->value_off < min_off || r->value_off > h->length ||
        len > h->length - r->value_off) {
        len = 0;
        return nullptr;
    }
    return attr + r->value_off;
}

bool ParseRecord(const BYTE* rec, uint32_t rec_size, uint64_t index, MftFile& best) {
    if (rec_size < sizeof(FileRecord)) return false;
    const auto* hdr = reinterpret_cast<const FileRecord*>(rec);
    if (hdr->magic != 0x454C4946) return false; // 'FILE'
    if ((hdr->flags & 1) == 0) return true; // not in use
    if (hdr->base != 0) return true;        // extension record; base already holds names
    if (hdr->bytes_used > rec_size || hdr->attr_off < sizeof(FileRecord) ||
        hdr->attr_off > hdr->bytes_used)
        return false;
    best.frn = (static_cast<uint64_t>(hdr->seq) << 48) | (index & 0xFFFFFFFFFFFFULL);
    best.is_dir = (hdr->flags & 2) != 0;
    uint8_t best_name_type = 0xFF;
    uint64_t data_size = 0;
    bool have_data = false;

    const BYTE* p = rec + hdr->attr_off;
    const BYTE* end = rec + hdr->bytes_used;
    for (;;) {
        const size_t remaining = static_cast<size_t>(end - p);
        if (remaining < sizeof(uint32_t)) return false;
        uint32_t type = 0;
        std::memcpy(&type, p, sizeof(type));
        if (type == kAttrEnd) break;
        if (remaining < sizeof(AttrHeader)) return false;
        const auto* a = reinterpret_cast<const AttrHeader*>(p);
        if (a->length < sizeof(AttrHeader) || a->length > remaining || a->length % 8 != 0)
            return false;
        const bool unnamed = a->name_len == 0;

        if (a->type == kAttrStdInfo && !a->non_resident) {
            uint32_t vlen = 0;
            const BYTE* v = AttrValue(p, vlen);
            if (!v || vlen < 24) return false;
            std::memcpy(&best.mtime, v + 8, 8); // last modification
            if (vlen >= 36) {
                uint32_t attrs = 0;
                std::memcpy(&attrs, v + 32, 4);
                if (attrs & FILE_ATTRIBUTE_DIRECTORY) best.is_dir = true;
            }
        } else if (a->type == kAttrFileName && !a->non_resident) {
            uint32_t vlen = 0;
            const BYTE* v = AttrValue(p, vlen);
            if (!v || vlen < 66) return false;
            uint64_t parent = 0, fsize = 0;
            std::memcpy(&parent, v, 8);
            std::memcpy(&fsize, v + 48, 8);
            const BYTE nlen = v[64];
            const BYTE ntype = v[65];
            const uint32_t nbytes = static_cast<uint32_t>(nlen) * 2;
            auto rank = [](uint8_t t) { return (t == 1 || t == 3) ? 0 : (t == 0 ? 1 : 2); };
            if (nbytes > vlen - 66 || !nlen) return false;
            if (best.name.empty() || rank(ntype) < rank(best_name_type)) {
                best.parent = parent;
                best.name.assign(reinterpret_cast<const wchar_t*>(v + 66), nlen);
                best.name_type = ntype;
                best_name_type = ntype;
                if (!have_data) best.size = fsize;
            }
        } else if (a->type == kAttrData && unnamed) {
            if (a->non_resident) {
                if (a->length < sizeof(AttrHeader) + sizeof(AttrNonResident)) return false;
                auto* nr = reinterpret_cast<const AttrNonResident*>(p + sizeof(AttrHeader));
                data_size = nr->real_size;
                have_data = true;
            } else {
                uint32_t vlen = 0;
                if (!AttrValue(p, vlen)) return false;
                data_size = vlen;
                have_data = true;
            }
        }
        p += a->length;
    }
    if (have_data) best.size = data_size;
    return true;
}

} // namespace mft

MftReadStatus EnumerateMft(HANDLE volume, std::atomic<bool>* running,
                           const std::function<void(size_t)>& progress,
                           const std::function<bool(MftFile&&)>& emit,
                           const std::function<void()>& reset,
                           const MftReadIo* io) {
    const auto stopped = [&] { return running && !running->load(); };
    if (stopped()) return MftReadStatus::Cancelled;
    if (!reset || (io && (!io->query || !io->record))) return MftReadStatus::Failed;
    NTFS_VOLUME_DATA_BUFFER vd{};
    DWORD bytes = 0;
    const bool queried = io ? io->query(vd) :
        DeviceIoControl(volume, FSCTL_GET_NTFS_VOLUME_DATA, nullptr, 0, &vd, sizeof(vd), &bytes, nullptr)
            && bytes >= sizeof(vd);
    if (stopped()) return MftReadStatus::Cancelled;
    const DWORD size = vd.BytesPerFileRecordSegment;
    if (!queried || size < 512 || size > 65536 || (size & (size - 1)) ||
        vd.MftValidDataLength.QuadPart <= 0 || vd.MftValidDataLength.QuadPart % size != 0)
        return MftReadStatus::Failed;

    constexpr uint64_t index_mask = 0xFFFFFFFFFFFFULL;
    uint64_t cursor = static_cast<uint64_t>(vd.MftValidDataLength.QuadPart) / size - 1;
    if (cursor > index_mask) return MftReadStatus::Failed;
    using Output = NTFS_FILE_RECORD_OUTPUT_BUFFER;
    const DWORD capacity = static_cast<DWORD>(sizeof(Output) - 1) + size;
    std::vector<BYTE> buffer(capacity);
    auto* output = reinterpret_cast<Output*>(buffer.data());
    size_t count = 0;
    const auto accept = [&](MftFile&& file) {
        if (file.name.empty()) return MftReadStatus::Complete;
        ++count;
        if (progress && count % 50000 == 0) progress(count);
        if (stopped()) return MftReadStatus::Cancelled;
        if (!emit(std::move(file))) return stopped() ? MftReadStatus::Cancelled : MftReadStatus::Capped;
        return stopped() ? MftReadStatus::Cancelled : MftReadStatus::Complete;
    };
    const auto logical_record = [&](uint64_t ordinal, uint64_t& index, MftFile& file) {
        if (stopped()) return false;
        NTFS_FILE_RECORD_INPUT_BUFFER input{};
        input.FileReferenceNumber.QuadPart = static_cast<LONGLONG>(ordinal);
        bytes = 0;
        const bool read = io ? io->record(ordinal, *output, capacity, bytes) :
            DeviceIoControl(volume, FSCTL_GET_NTFS_FILE_RECORD, &input, sizeof(input),
                            output, capacity, &bytes, nullptr) != FALSE;
        if (stopped() || !read || bytes > capacity || bytes < offsetof(Output, FileRecordBuffer) + size ||
            output->FileRecordLength != size) return false;
        index = static_cast<uint64_t>(output->FileReferenceNumber.QuadPart) & index_mask;
        return index <= ordinal && mft::ParseRecord(output->FileRecordBuffer, size, index, file);
    };

    if (!io || io->layout) {
        const auto status = mft::EnumerateLayout(volume, io, stopped, logical_record, accept);
        if (stopped()) return MftReadStatus::Cancelled;
        if (status == MftReadStatus::Complete && count) return status;
        if (status == MftReadStatus::Cancelled || status == MftReadStatus::Capped) return status;
        if (count) reset();
        count = 0;
    }

    // NTFS returns the first in-use record at or below the requested ordinal.
    // Advance from the returned ordinal, ignoring the sequence bits of the FRN.
    for (;;) {
        uint64_t index = 0;
        MftFile file;
        if (!logical_record(cursor, index, file))
            return stopped() ? MftReadStatus::Cancelled : MftReadStatus::Failed;
        const auto status = accept(std::move(file));
        if (status != MftReadStatus::Complete) return status;
        if (!index) break;
        cursor = index - 1;
    }
    if (stopped()) return MftReadStatus::Cancelled;
    return count ? MftReadStatus::Complete : MftReadStatus::Failed;
}

} // namespace pulse::index

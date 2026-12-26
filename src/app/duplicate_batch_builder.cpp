// SPDX-License-Identifier: Apache-2.0

#include "duplicate_batch_builder.h"
#include <cstring>

namespace pulse::app {

std::shared_ptr<ops::DuplicateBatch> BuildDuplicateBatch(std::span<const DuplicateGroup> groups) {
    if (groups.empty()) return {};
    auto batch = std::make_shared<ops::DuplicateBatch>();
    batch->groups.reserve(groups.size());
    for (const auto& source : groups) {
        if (source.files.size() < 2 || source.keep_index >= source.files.size()) return {};
        auto& set = batch->groups.emplace_back();
        set.id = source.id;
        set.size = source.size;
        set.extras.reserve(source.files.size() - 1);
        for (size_t i = 0; i < source.files.size(); ++i) {
            const auto& file = source.files[i];
            if (!file.proof || file.size != set.size) return {};
            if (!i) set.digest = file.proof->sha256;
            if (set.digest != file.proof->sha256) return {};
            auto& member = i == source.keep_index ? set.keeper : set.extras.emplace_back();
            member.path = file.path;
            member.modified = file.modified;
            member.identity.extended = true;
            member.identity.value.VolumeSerialNumber = file.proof->volume;
            std::memcpy(member.identity.value.FileId.Identifier, file.proof->file_id.data(), sizeof(FILE_ID_128));
        }
    }
    return batch;
}

} // namespace pulse::app

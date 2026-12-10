// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace pulse::fs { struct DirEntry; }

namespace pulse::model {

// Paged rows for presentation. Reading an uncached row requests it asynchronously.
class ContentResultRows {
public:
    virtual ~ContentResultRows() = default;
    virtual size_t Count() const = 0;
    virtual uint64_t Revision() const = 0;
    virtual bool Ready(size_t index) const = 0;
    virtual void Prefetch(size_t index) const = 0;
    virtual bool GetForDisplay(size_t index, fs::DirEntry& entry, std::wstring& snippet) const = 0;
};

} // namespace pulse::model

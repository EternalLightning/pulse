// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "duplicate_batch.h"
#include "delete_service.h"
#include "../common/unique_resource.h"
#include <functional>

namespace pulse::ops {

// Keep read leases local to RunDelete. Queued retries must acquire new ones.
class DuplicateRecycleGuard {
public:
    bool Verify(const DuplicateBatch& batch, DeletePlan& plan, const std::atomic_bool& cancel,
                const std::function<void(size_t, const std::wstring&)>& progress, std::wstring& error);
    bool Current(const DuplicateBatch& batch) const;
    std::vector<FileIdentity> targets;

private:
    struct Close { void operator()(HANDLE h) const noexcept { CloseHandle(h); } };
    std::vector<UniqueResource<HANDLE, nullptr, Close>> leases_;
    std::vector<const DuplicateMember*> keepers_;
};

} // namespace pulse::ops

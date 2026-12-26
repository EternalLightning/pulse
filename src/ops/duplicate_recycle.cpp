// SPDX-License-Identifier: Apache-2.0

#include "duplicate_recycle.h"
#include "duplicate_plan.h"
#include "transfer_hash.h"
#include "../fs/cloud_state.h"

namespace pulse::ops {
namespace {
bool SameVersion(HANDLE file, const DuplicateMember& member, uint64_t size) {
    FileIdentity id;
    BY_HANDLE_FILE_INFORMATION info{};
    if (!member.identity.Valid() || !member.identity.extended ||
        !ReadFileIdentity(file, id) || id != member.identity ||
        !GetFileInformationByHandle(file, &info) || fs::IsCloudPlaceholder(info.dwFileAttributes) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) return false;
    const auto modified = (uint64_t{info.ftLastWriteTime.dwHighDateTime} << 32) | info.ftLastWriteTime.dwLowDateTime;
    return modified == member.modified && ((uint64_t{info.nFileSizeHigh} << 32) | info.nFileSizeLow) == size;
}
} // namespace

bool DuplicateRecycleGuard::Verify(const DuplicateBatch& batch, DeletePlan& plan, const std::atomic_bool& cancel,
    const std::function<void(size_t, const std::wstring&)>& progress, std::wstring& error) {
    const auto invalid = [&] {
        error = l10n::Pick(L"查重清单已变化，请重新检查。", L"Review the changed duplicate selection.");
        return false;
    };
    if (cancel || batch.revoked || !MatchesDuplicatePlan(batch, plan)) return invalid();
    std::vector<DeleteTarget> verified;
    std::vector<uint8_t> buffer;
    const std::atomic_bool paused{false};
    size_t cursor = 0, skipped = 0;
    std::wstring failures;
    for (const auto& group : batch.groups) {
        if (cancel || batch.revoked) return invalid();
        const size_t start = cursor;
        std::wstring reason;
        for (const auto& file : group.extras) {
            const auto& target = plan.targets[cursor++];
            if (target.disposition != DeleteDisposition::RecycleRequested)
                reason = std::wstring(l10n::Pick(L"无法移入回收站", L"Recycling unavailable")) + L" | " + file.path;
        }
        const size_t before = leases_.size();
        size_t checked = start;
        const auto check = [&](const DuplicateMember& file, bool keep) {
            if (cancel || batch.revoked || !reason.empty()) return;
            progress(checked, file.path);
            if (!keep) ++checked;
            // Deny writes to all members and renames/deletion of the keeper.
            // The Shell needs delete sharing to move the extras to the bin.
            HANDLE raw = CreateFileW(file.path.c_str(), GENERIC_READ,
                keep ? FILE_SHARE_READ : FILE_SHARE_READ | FILE_SHARE_DELETE,
                nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OPEN_NO_RECALL |
                FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
            if (raw == INVALID_HANDLE_VALUE) {
                const auto code = GetLastError();
                reason = format::FileOperationErrorText(HRESULT_FROM_WIN32(code)) + L" | " + file.path;
                return;
            }
            UniqueResource<HANDLE, nullptr, Close> lease(raw);
            std::array<uint8_t, 32> digest{};
            if (!SameVersion(raw, file, group.size) ||
                !Sha256Handle(raw, file.path, cancel, paused, digest, reason, buffer) ||
                digest != group.digest || !SameVersion(raw, file, group.size)) {
                if (reason.empty()) reason = std::wstring(l10n::Pick(L"文件已变化或无法验证", L"Changed or unverifiable file")) +
                    L" | " + file.path;
                return;
            }
            leases_.push_back(std::move(lease));
        };
        check(group.keeper, true);
        for (const auto& file : group.extras) check(file, false);
        if (cancel || batch.revoked) return invalid();
        if (!reason.empty()) {
            ++skipped;
            if (skipped <= 5) failures += L"\n" + reason;
            leases_.resize(before);
            continue;
        }
        if (group.size > (UINT64_MAX - plan.duplicate_bytes) / group.extras.size()) return invalid();
        plan.duplicate_bytes += group.size * group.extras.size();
        ++plan.duplicate_groups;
        keepers_.push_back(&group.keeper);
        for (size_t i = start; i < cursor; ++i) {
            targets.push_back(group.extras[i - start].identity);
            verified.push_back(std::move(plan.targets[i]));
        }
    }
    if (skipped) {
        plan.duplicate_skipped = l10n::Pick(L"已跳过 ", L"Skipped ");
        plan.duplicate_skipped += std::to_wstring(skipped) + l10n::Pick(L" 组。", L" group(s).");
        if (skipped > 5) plan.duplicate_skipped += l10n::Pick(L"仅列出前 5 组原因。", L" Showing the first 5 issues.");
        plan.duplicate_skipped += failures;
    }
    plan.targets = std::move(verified);
    if (plan.targets.empty()) error = plan.duplicate_skipped;
    return !plan.targets.empty();
}

bool DuplicateRecycleGuard::Current(const DuplicateBatch& batch) const {
    for (const auto* keeper : keepers_) {
        FileIdentity id;
        if (!ReadPathFileIdentity(keeper->path, id) || id != keeper->identity) return false;
    }
    return !batch.revoked;
}

} // namespace pulse::ops

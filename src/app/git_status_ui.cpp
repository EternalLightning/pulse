// SPDX-License-Identifier: Apache-2.0
#include "app_ui_schedule.h"
#include "git_status_ui.h"
#include "app_runtime.h"
#include "cloud_roots.h"

namespace pulse {

namespace app {
struct GitStatusRefresh {
    std::wstring path;
    std::wstring root;
    std::weak_ptr<const std::vector<fs::DirEntry>> snapshot;
    uint64_t index_revision = 0;
    std::shared_ptr<const fs::GitStatuses> result;
    std::atomic_bool ready = false;
    bool consumed = false;
};
}

bool TickGitStatus(AppState& s) {
    std::vector<app::Pane*> panes;
    if (const auto* layout = s.window_tabs.Active()) {
        if (layout->root) layout->root->CollectPanes(panes);
        else for (const auto& pane : layout->panes) if (pane) panes.push_back(pane.get());
    }
    std::unordered_set<std::wstring> active_roots;
    bool dirty = false;
    const bool visible = IsWindowVisible(s.hwnd) && !IsIconic(s.hwnd);
    for (auto* pane : panes) {
        auto* tab = pane->ActiveTab();
        if (!tab) continue;
        if (!visible || tab->view_mode != ui::ViewMode::Details || tab->git_root.empty() ||
            !tab->snapshot || tab->listing_failed || app::IsUnderCloudFilesRoot(tab->current_path) ||
            (tab->details_columns.configured &&
                std::find(tab->details_columns.order.begin(), tab->details_columns.order.end(),
                    model::DetailsColumnKind::Cloud) == tab->details_columns.order.end())) {
            tab->git_status_refresh.reset();
            continue;
        }
        auto& watch = s.git_status_watches[tab->git_root];
        if (!watch) {
            watch = std::make_unique<app::GitStatusWatch>();
            std::wstring metadata_path = tab->git_root;
            if (!metadata_path.ends_with(L'\\')) metadata_path += L'\\';
            metadata_path += L".git";
            watch->watch.Start(metadata_path, [revision = watch->revision, hwnd = s.hwnd]
                (bool overflow, std::vector<fs::DirNotifyEvent> events) {
                const auto affects_status = [](std::wstring_view name) {
                    return path::EqualInsensitive(name, L"index") || path::EqualInsensitive(name, L"HEAD");
                };
                if (!overflow && !std::any_of(events.begin(), events.end(), [&](const auto& event) {
                    return affects_status(event.name) || affects_status(event.old_name);
                })) return;
                revision->fetch_add(1, std::memory_order_relaxed);
                PostMessageW(hwnd, WM_GIT_STATUS_CHANGED, 0, 0);
            });
        }
        active_roots.insert(tab->git_root);
        const auto revision = watch->revision->load(std::memory_order_relaxed);
        auto& request = tab->git_status_refresh;
        if (tab->pending_generation) {
            request.reset();
            continue;
        }
        if (!request || request->path != tab->current_path || request->root != tab->git_root ||
            request->snapshot.lock() != tab->snapshot || request->index_revision != revision) {
            request = std::make_shared<app::GitStatusRefresh>();
            request->path = tab->current_path;
            request->root = tab->git_root;
            request->snapshot = tab->snapshot;
            request->index_revision = revision;
            const std::weak_ptr<app::GitStatusRefresh> target = request;
            const auto cancelled = [target] { return target.expired(); };
            if (!s.worker.EnqueueIo(
                [target, cancelled, root = request->root, folder = request->path] {
                    if (cancelled()) return;
                    std::shared_ptr<const fs::GitStatuses> statuses;
                    try {
                        statuses = fs::ReadGitStatuses(root, folder, cancelled);
                    } catch (...) {}
                    if (const auto ready = target.lock()) {
                        ready->result = std::move(statuses);
                        ready->ready.store(true, std::memory_order_release);
                    }
                },
                [target, hwnd = s.hwnd] {
                    if (!target.expired()) PostMessageW(hwnd, WM_GIT_STATUS_CHANGED, 0, 0);
                })) request.reset();
        } else if (!request->consumed && request->ready.load(std::memory_order_acquire)) {
            request->consumed = true;
            const auto& updated = request->result;
            if (updated != tab->git_statuses &&
                (!updated || !tab->git_statuses || *updated != *tab->git_statuses)) {
                tab->git_statuses = updated;
                dirty = true;
            }
        }
    }
    std::erase_if(s.git_status_watches, [&](const auto& item) { return !active_roots.contains(item.first); });
    return dirty;
}

void StopGitStatus(AppState& s) {
    s.git_status_watches.clear();
    ForEachPane(s, [](app::Pane& pane) {
        if (auto* tab = pane.ActiveTab()) tab->git_status_refresh.reset();
    });
}

} // namespace pulse

// SPDX-License-Identifier: Apache-2.0
#include "app_state.h"
#include "git_status_ui.h"
#include "../ui/file_operation_dialog.h"
#include "../ui/operation_center.h"
#include "../ui/text_diff_window.h"

namespace pulse {

AppState::AppState()
    : AppCoreOwner(std::make_unique<AppCore>()), core(*owned_core),
      renderer(core.render_caches), tray(core.tray), places(core.places),
      ctxMenuPrefs(core.context_menu_prefs), appPrefs(core.app_prefs),
      searchHistory(core.search_history), searchHistoryWriter(core.search_history_writer),
      single_instance(core.single_instance), savedSearches(core.saved_searches) {}

AppState::AppState(AppCore& shared)
    : AppCoreOwner(), core(shared), renderer(core.render_caches),
      tray(core.tray), places(core.places), ctxMenuPrefs(core.context_menu_prefs),
      appPrefs(core.app_prefs), searchHistory(core.search_history),
      searchHistoryWriter(core.search_history_writer), single_instance(core.single_instance),
      savedSearches(core.saved_searches) {}

AppState::~AppState() = default;

} // namespace pulse

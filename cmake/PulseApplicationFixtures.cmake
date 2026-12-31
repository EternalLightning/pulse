# SPDX-License-Identifier: Apache-2.0

# Default fixtures link the same objects that are linked into Pulse.exe.
function(pulse_use_application_objects target)
    target_link_libraries(${target} PRIVATE pulse_application_objects)
    target_link_options(${target} PRIVATE $<$<CONFIG:Release>:/LTCG>)
endfunction()

# These definitions affect application code as well as the fixture entry point.
function(pulse_use_instrumented_application target)
    # The generated PCH source and its outputs belong to the original target.
    target_sources(${target} PRIVATE
        "$<FILTER:$<TARGET_PROPERTY:pulse_application_objects,SOURCES>,EXCLUDE,cmake_pch[.]cxx$>")
    target_link_libraries(${target} PRIVATE pulse_application_config)
    target_compile_definitions(${target} PRIVATE ${ARGN})
endfunction()

option(PULSE_BUILD_ARCHITECTURE_FIXTURES "Build architecture integration fixtures" OFF)
if(PULSE_BUILD_ARCHITECTURE_FIXTURES)
    add_executable(pulse_entry_order_application_test
        src/bench/entry_order_application_fixture_test.cpp)
    add_executable(pulse_directory_contract_application_test
        src/bench/directory_contract_application_test.cpp)
    add_executable(pulse_notify_patch_application_test
        src/bench/notify_patch_application_test.cpp)
    add_executable(pulse_filename_search_application_test
        src/bench/filename_search_application_test.cpp)
    add_executable(pulse_rename_enter_test
        src/bench/rename_enter_test.cpp)
    add_executable(pulse_archive_navigation_test
        src/bench/archive_navigation_test.cpp)
    add_executable(pulse_multiwindow_application_test
        src/bench/multiwindow_application_test.cpp)
    add_executable(pulse_content_refresh_test EXCLUDE_FROM_ALL
        src/bench/content_refresh_test.cpp)
    add_executable(pulse_titlebar_layout_test
        src/bench/titlebar_layout_test.cpp)
    add_executable(tab_close_interaction_test EXCLUDE_FROM_ALL
        src/bench/tab_close_interaction_test.cpp)
    pulse_use_application_objects(tab_close_interaction_test)
    add_executable(pulse_permission_operation_prompt_ui_test
        src/bench/permission_operation_prompt_ui_test.cpp)
    add_executable(pulse_pane_animation_application_test
        src/bench/pane_animation_application_test.cpp src/bench/content_reveal_ui_test.cpp)
    add_executable(pulse_file_selection_ui_test
        src/bench/file_selection_ui_test.cpp src/bench/sidebar_starred_ui_test.cpp
        src/bench/window_size_lock_ui_test.cpp src/bench/tab_indicator_ui_test.cpp
        src/bench/status_bar_ui_test.cpp src/bench/archive_presentation_ui_test.cpp
        src/bench/recycle_toolbar_ui_test.cpp
        src/bench/operation_center_application_test.cpp)
    add_executable(pulse_group_toolbar_ui_test
        src/bench/group_toolbar_ui_test.cpp)
    add_executable(pulse_hosted_edit_stability_test src/bench/hosted_edit_stability_test.cpp)
    add_executable(pulse_address_edit_stability_test src/bench/address_edit_stability_test.cpp)
    add_executable(pulse_removable_search_routing_test src/bench/removable_search_routing_test.cpp)
    add_executable(pulse_folder_sizes_ui_cache_test src/bench/folder_sizes_ui_cache_test.cpp)
    add_executable(pulse_text_render_settings_test src/bench/text_render_settings_test.cpp)
    add_executable(pulse_context_menu_settings_ui_test src/bench/context_menu_settings_ui_test.cpp)
    add_executable(pulse_takeover_delivery_fixture_test src/bench/takeover_delivery_fixture_test.cpp)
    add_executable(pulse_empty_state_render_test src/bench/empty_state_render_test.cpp)
    add_executable(pulse_virtual_location_navigation_test src/bench/virtual_location_navigation_test.cpp)
    add_executable(pulse_file_picker_commands_test src/bench/file_picker_commands_fixture_test.cpp)
    add_executable(pulse_file_picker_size_test src/bench/file_picker_size_fixture_test.cpp)
    add_executable(pulse_file_picker_tree_motion_test src/bench/file_picker_tree_motion_test.cpp)
    pulse_use_application_objects(pulse_file_picker_tree_motion_test)
    add_executable(pulse_terminal_appearance_test src/bench/terminal_appearance_test.cpp)
    add_executable(pulse_file_dialog_takeover_test
        src/bench/file_dialog_takeover_test.cpp
        src/shell_bridge/file_dialog_client_state.cpp
        src/shell_bridge/file_dialog_contract.cpp
        src/shell_bridge/file_dialog_events.cpp
        src/shell_bridge/file_dialog_wrapper.cpp
        src/shell_bridge/picker_shell_results.cpp)
    add_executable(pulse_upstream_adaptation_test src/bench/upstream_adaptation_test.cpp
        src/bench/window_transfer_regression_test.cpp src/bench/network_access_application_test.cpp)
    add_executable(pulse_global_search_window_test
        src/bench/global_search_window_test.cpp)
    # This fixture includes the search window implementation to exercise its internal state.
    target_sources(pulse_global_search_window_test PRIVATE
        "$<FILTER:$<TARGET_OBJECTS:pulse_application_objects>,EXCLUDE,global_search_window[.]cpp[.](obj|o)$>")
    target_link_libraries(pulse_global_search_window_test PRIVATE pulse_application_config)
    target_link_options(pulse_global_search_window_test PRIVATE $<$<CONFIG:Release>:/LTCG>)

    add_executable(pulse_playback_ui_test
        src/bench/playback_ui_test.cpp src/bench/localization_test.rc
        src/ui/quick_preview_window.cpp src/ui/quick_preview_playback.cpp
        src/ui/thumbnail_cache.cpp src/ui/thumbnail_disk_cache.cpp
        src/ui/preview_handler_host.cpp src/ui/video_preview.cpp src/ui/window_material.cpp
        src/ui/fluent_menu.cpp src/ui/edit_host.cpp src/ui/ui_compositor.cpp
        src/ui/fluent_components.cpp src/ui/typography.cpp src/ui/tab_shape.cpp
        src/ui/dialog_lifecycle.cpp src/ui/file_operation_dialog.cpp src/ui/window_helpers.cpp
        src/ops/clipboard.cpp src/ops/file_lock_owner.cpp)
    target_link_libraries(pulse_playback_ui_test PRIVATE pulse_application_config)
    pulse_enable_lumatext(pulse_playback_ui_test)
    add_dependencies(pulse_playback_ui_test pulse_preview)

    foreach(application_fixture IN ITEMS
            pulse_entry_order_application_test pulse_notify_patch_application_test
            pulse_filename_search_application_test pulse_rename_enter_test pulse_archive_navigation_test
            pulse_multiwindow_application_test pulse_content_refresh_test pulse_titlebar_layout_test
            pulse_file_selection_ui_test pulse_context_menu_settings_ui_test
            pulse_takeover_delivery_fixture_test pulse_empty_state_render_test pulse_virtual_location_navigation_test
            pulse_hosted_edit_stability_test pulse_address_edit_stability_test
            pulse_removable_search_routing_test pulse_text_render_settings_test pulse_upstream_adaptation_test
            pulse_pane_animation_application_test pulse_group_toolbar_ui_test pulse_file_dialog_takeover_test
            pulse_file_picker_commands_test pulse_file_picker_size_test pulse_terminal_appearance_test)
        pulse_use_application_objects(${application_fixture})
    endforeach()
    foreach(fixture_with_payload IN ITEMS
            pulse_hosted_edit_stability_test pulse_address_edit_stability_test pulse_removable_search_routing_test
            pulse_folder_sizes_ui_cache_test pulse_text_render_settings_test pulse_upstream_adaptation_test
            pulse_pane_animation_application_test pulse_group_toolbar_ui_test pulse_file_dialog_takeover_test
            pulse_file_picker_commands_test pulse_file_picker_size_test pulse_terminal_appearance_test)
        add_dependencies(${fixture_with_payload} pulse)
    endforeach()
    foreach(fixture_with_src_includes IN ITEMS
            pulse_hosted_edit_stability_test pulse_address_edit_stability_test pulse_removable_search_routing_test
            pulse_folder_sizes_ui_cache_test pulse_text_render_settings_test pulse_upstream_adaptation_test
            pulse_pane_animation_application_test pulse_group_toolbar_ui_test pulse_file_dialog_takeover_test
            pulse_file_picker_commands_test pulse_file_picker_size_test pulse_terminal_appearance_test
            pulse_context_menu_settings_ui_test pulse_takeover_delivery_fixture_test
            pulse_empty_state_render_test pulse_virtual_location_navigation_test)
        target_include_directories(${fixture_with_src_includes} PRIVATE src)
    endforeach()

    pulse_use_instrumented_application(pulse_folder_sizes_ui_cache_test PULSE_FOLDER_SIZES_TESTING=1)
    pulse_use_instrumented_application(pulse_permission_operation_prompt_ui_test PULSE_UI_TEST_HOOKS=1)
    pulse_use_instrumented_application(pulse_directory_contract_application_test
        PULSE_WORKER_TESTING=1 PULSE_NET_CACHE_TESTING=1)
endif()

option(PULSE_BUILD_PROGRESS_UI_TESTS "Build the content-search progress renderer fixture" OFF)
if(PULSE_BUILD_PROGRESS_UI_TESTS)
    add_executable(pulse_content_progress_ui_test src/bench/content_progress_ui_test.cpp)
    pulse_use_application_objects(pulse_content_progress_ui_test)
endif()

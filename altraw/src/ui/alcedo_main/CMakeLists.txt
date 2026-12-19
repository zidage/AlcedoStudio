# Alcedo UI shell target ownership.

set(ALCEDO_UI_ROOT "${ALCEDO_SRC_ROOT}/ui")
set(ALCEDO_UI_SHELL_ROOT "${ALCEDO_UI_ROOT}/alcedo_main")

def_library(UiLocalization
    SOURCES
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/i18n.hpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/language_manager.hpp"
        "${ALCEDO_UI_SHELL_ROOT}/i18n.cpp"
        "${ALCEDO_UI_SHELL_ROOT}/language_manager.cpp"
    PUBLIC_DEPS
        Qt6::Core
        Qt6::Qml
)

def_library(EditorViewerLogic
    SOURCES
        "${ALCEDO_UI_ROOT}/edit_viewer/edit_viewer_overlay_geometry.cpp"
        "${ALCEDO_UI_ROOT}/edit_viewer/viewport_mapper.cpp"
        "${ALCEDO_UI_ROOT}/edit_viewer/mask_edit_geometry.cpp"
        "${ALCEDO_UI_ROOT}/edit_viewer/ai_mask_prompt_geometry.cpp"
        "${ALCEDO_UI_ROOT}/edit_viewer/mask_overlay_geometry.cpp"
        "${ALCEDO_UI_ROOT}/edit_viewer/overlay_triangle_primitives.cpp"
        "${ALCEDO_UI_ROOT}/edit_viewer/ai_mask_input_overlay_geometry.cpp"
        "${ALCEDO_UI_ROOT}/edit_viewer/mask_overlay_layout.cpp"
        "${ALCEDO_UI_ROOT}/edit_viewer/overlay_cursor.cpp"
        "${ALCEDO_UI_ROOT}/edit_viewer/crop_geometry.cpp"
        "${ALCEDO_UI_ROOT}/edit_viewer/view_transform_controller.cpp"
        "${ALCEDO_UI_ROOT}/edit_viewer/crop_interaction_controller.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/edit_viewer/edit_viewer_overlay_geometry.hpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/edit_viewer/viewer_state.hpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/edit_viewer/viewport_mapper.hpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/edit_viewer/mask_edit_geometry.hpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/edit_viewer/ai_mask_prompt_geometry.hpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/edit_viewer/mask_overlay_geometry.hpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/edit_viewer/overlay_triangle_primitives.hpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/edit_viewer/ai_mask_input_overlay_geometry.hpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/edit_viewer/mask_overlay_layout.hpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/edit_viewer/overlay_cursor.hpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/edit_viewer/crop_geometry.hpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/edit_viewer/view_transform_controller.hpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/edit_viewer/crop_interaction_controller.hpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/edit_viewer/frame_sink.hpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/edit_viewer/frame_sink_tap.hpp"
    PUBLIC_DEPS
        Qt6::Core
        Qt6::Gui
        opencv_core
        EditMaskCore
        EditGeometry
)

# Conversion of display-encoded photo pixels to a monitor ICC profile
# (docs/roadmap/altraw/ui/windows_display_icc_color_management_plan.md, W1).
def_library(DisplayColorTransform
    SOURCES
        "${ALCEDO_UI_ROOT}/edit_viewer/display_color_transform.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/edit_viewer/display_color_transform.hpp"
    PUBLIC_DEPS
        Qt6::Gui
        opencv_core
        ColorEncodingCatalog
    PRIVATE_DEPS
        lcms2::lcms2
)

# The monitor profile of a window and the destination of its photo surfaces (W2). The monitor
# query exists on Windows only; elsewhere the destination is NoWindow.
set(WINDOW_DISPLAY_DESTINATION_SRCS
    "${ALCEDO_UI_ROOT}/edit_viewer/window_display_destination.cpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/edit_viewer/window_display_destination.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/edit_viewer/monitor_color_profile.hpp"
)
if(WIN32)
    list(APPEND WINDOW_DISPLAY_DESTINATION_SRCS
        "${ALCEDO_UI_ROOT}/edit_viewer/monitor_color_profile_win.cpp"
    )
endif()
def_library(WindowDisplayDestination
    SOURCES ${WINDOW_DISPLAY_DESTINATION_SRCS}
    PUBLIC_DEPS
        Qt6::Core
        Qt6::Gui
        DisplayColorTransform
    PRIVATE_DEPS
        AppDiagnostics
)
if(WIN32)
    # MonitorFromWindow / QueryDisplayConfig (user32), CreateDCW / GetICMProfileW (gdi32).
    target_link_libraries(WindowDisplayDestination PRIVATE user32 gdi32)
endif()

# The data of the Display profile tile of Settings > LUTs and Color Management (W4).
def_library(DisplayProfileReadout
    SOURCES
        "${ALCEDO_UI_SHELL_ROOT}/album_backend/display_profile_readout.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/display_profile_readout.hpp"
    PUBLIC_DEPS
        Qt6::Core
        Qt6::Gui
        Qt6::Qml
        WindowDisplayDestination
)

def_library(BackgroundTaskController
    SOURCES
        "${ALCEDO_UI_SHELL_ROOT}/album_backend/background_task_controller.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/background_task_controller.hpp"
    PUBLIC_DEPS Qt6::Core
)

# The place that receives the error records and selects their display position (#1299).
def_library(ErrorRecordService
    SOURCES
        "${ALCEDO_UI_SHELL_ROOT}/album_backend/error_record_service.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/error_record_service.hpp"
    PUBLIC_DEPS Qt6::Core UiLocalization ErrorRecord
    PRIVATE_DEPS AppDiagnostics
)

# The change notifications of the mounted directories (mounted_folder_plan.md, MF7, P11).
set(MOUNT_DIRECTORY_WATCHER_SRCS
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/mount_directory_watcher_qt.cpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/mount_directory_watcher.hpp"
)
if(WIN32)
    list(APPEND MOUNT_DIRECTORY_WATCHER_SRCS
        "${ALCEDO_UI_SHELL_ROOT}/album_backend/mount_directory_watcher_win.cpp"
    )
endif()
def_library(MountDirectoryWatcher
    SOURCES ${MOUNT_DIRECTORY_WATCHER_SRCS}
    PUBLIC_DEPS
        Qt6::Core
    PRIVATE_DEPS
        UiLocalization
)
if(WIN32)
    # The message-only window and the device notifications of the Windows watcher.
    target_link_libraries(MountDirectoryWatcher PRIVATE user32)
endif()

# The scan triggers of the mounted folders (mounted_folder_plan.md, MF7): project open,
# application activation, and the directory watcher.
def_library(MountScanCoordinator
    SOURCES
        "${ALCEDO_UI_SHELL_ROOT}/album_backend/mount_scan_coordinator.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/mount_scan_coordinator.hpp"
    PUBLIC_DEPS
        Qt6::Core
        ErrorRecord
        BackgroundTaskController
        MountDirectoryWatcher
        MountService
    PRIVATE_DEPS
        UiLocalization
)

def_library(AgentControlOwner
    SOURCES
        "${ALCEDO_UI_SHELL_ROOT}/album_backend/agent_control_owner.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/agent_control_owner.hpp"
    PUBLIC_DEPS BackgroundTaskController UiLocalization Qt6::Core
)

# Publishes AI model package installs as background tasks (AI Models plan, AM1).
def_library(AiModelDownloadTaskPublisher
    SOURCES
        "${ALCEDO_UI_SHELL_ROOT}/album_backend/ai_model_download_task_publisher.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/ai_model_download_task_publisher.hpp"
    PUBLIC_DEPS AiModelPackageService BackgroundTaskController Qt6::Core
)

# Reusable plot pane: view transform, ordered layers, and pointer and key routing
# (docs/roadmap/altraw/edit/tone_curve_editor_plan.md, TC4). The layers draw with the
# antialiased triangle primitives of EditorViewerLogic.
def_library(EditorPlotPane
    SOURCES
        "${ALCEDO_UI_SHELL_ROOT}/plot_pane/plot_view_transform.cpp"
        "${ALCEDO_UI_SHELL_ROOT}/plot_pane/plot_primitives.cpp"
        "${ALCEDO_UI_SHELL_ROOT}/plot_pane/plot_layer.cpp"
        "${ALCEDO_UI_SHELL_ROOT}/plot_pane/plot_grid_layer.cpp"
        "${ALCEDO_UI_SHELL_ROOT}/plot_pane/plot_histogram_layer.cpp"
        "${ALCEDO_UI_SHELL_ROOT}/plot_pane/plot_polyline_layer.cpp"
        "${ALCEDO_UI_SHELL_ROOT}/plot_pane/plot_handle_layer.cpp"
        "${ALCEDO_UI_SHELL_ROOT}/plot_pane/plot_probe_layer.cpp"
        "${ALCEDO_UI_SHELL_ROOT}/plot_pane/plot_pane.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/plot_pane/plot_view_transform.hpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/plot_pane/plot_primitives.hpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/plot_pane/plot_layer.hpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/plot_pane/plot_grid_layer.hpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/plot_pane/plot_histogram_layer.hpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/plot_pane/plot_polyline_layer.hpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/plot_pane/plot_handle_layer.hpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/plot_pane/plot_probe_layer.hpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/plot_pane/plot_pane.hpp"
    PUBLIC_DEPS
        Qt6::Core
        Qt6::Gui
        Qt6::Qml
        Qt6::Quick
        EditorViewerLogic
)

add_library(AlbumBackendLib STATIC
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/project_maintenance_controller.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/project_maintenance_model.cpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/project_maintenance_controller.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/project_maintenance_model.hpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/application_module_host.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/project_module.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/library_module.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/library_module_edit_state.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_photo_list.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/album_section_model.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/library_display_model.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/photo_stack_controller.cpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/photo_stack_controller.hpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/album_thumbnail_model.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/justified_row_layout.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/library_grid_layout_model.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/classic_grid_layout.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/library_tile_layer.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/interaction_policy_controller.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/project_handler.cpp"
        "${ALCEDO_UI_SHELL_ROOT}/album_backend/thumbnail_manager.cpp"
        "${ALCEDO_UI_SHELL_ROOT}/album_backend/thumbnail_image_provider.cpp"
        "${ALCEDO_UI_SHELL_ROOT}/album_backend/mask_thumbnail_coordinator.cpp"
        "${ALCEDO_UI_SHELL_ROOT}/album_backend/mask_thumbnail_image_provider.cpp"
        "${ALCEDO_UI_SHELL_ROOT}/album_backend/comparison_presentation_image.cpp"
        "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_comparison_controller.cpp"
        "${ALCEDO_UI_SHELL_ROOT}/album_backend/system_icon_image_provider.cpp"
        "${ALCEDO_UI_SHELL_ROOT}/album_backend/folder_controller.cpp"
        "${ALCEDO_UI_SHELL_ROOT}/album_backend/folder_controller_mount.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/image_controller.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/stats_engine.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/search_controller.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/search_request_worker.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/search_session.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/semantic_generation_controller.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/model_download_controller.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/folder_import_scan_model.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/import_export.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/nikon_he_recovery_controller.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_session_controller.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_mask_creation_adapter.cpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_mask_creation_adapter.hpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_ai_mask_tool.cpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_ai_mask_tool.hpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_ai_denoise_control.cpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_ai_denoise_control.hpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/export_ai_denoise_control.cpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/export_ai_denoise_control.hpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_viewport_placeholder.cpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_viewport_placeholder.hpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_panel_presentation.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_curve_histogram_controller.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_eyedropper_controller.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_color_probe_model.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_inspect_cards_model.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/detail_inspect_region.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_detail_inspector.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_scope_controller.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_navigator_item.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_scope_item.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_scope_probe_markers.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_history_operation_publisher.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_adjustment_models.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_history_models.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_node_controller.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_node_layout_store.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_history_commit_presentation.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_node_graph_presentation.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/shortcut_registry.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/shortcut_registration.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_geometry_math.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_parameter_catalog_adapter.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_lens_catalog_model.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_camera_profile_list_model.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_tone_curve_model.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_color_temp_model.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_grade_white_balance_model.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_hls_model.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_cdl_trackball_model.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_cdl_trackball_item.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_lut_adjustment_model.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_lut_encoding_model.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/lut_library_query.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/lut_library_model.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/lut_library_controller.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/browser_preview_controller.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/browser_preview_image_provider.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/lut_preview_controller.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/editor_support/modules/curve.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/editor_support/modules/lens_calib.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/editor_support/modules/color_wheel.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/editor_support/modules/hls.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_session_pipeline_port.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_session_task_port.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_session_history_port.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_history_state_detail.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_history_shared_helpers.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_history_projection.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_history_mutation.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_history_version_refs.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_history_transfer.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_history_checkpoint.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_session_checkpoint_store.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_session_thumbnail_port.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_session_mask_asset_port.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_session_render_scheduler_port.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/presentation_registry.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/workspace_router.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/project_launch_coordinator.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/application_close_coordinator.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/library_selection.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/library_selection_operations.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/library_selection_marks.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/library_mutation_operations.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/export_queue.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/export_recipe_builder.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/editor_behavior_preferences.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/library_behavior_preferences.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/library_view_preferences.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/raw_import_look_settings_model.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/log_folder_controller.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/adjustment_transfer_controller.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/adjustment_transfer_dialog_model.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/adjustment_transfer_list_models.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/adjustment_transfer_apply_coordinator.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/preset_list_model.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/preset_controller.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/preset_preview_controller.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/library_preset_preview_source.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/editor_support/controllers/image_controller.cpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/application_module_host.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/project_module.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/project_launch_coordinator.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/application_close_coordinator.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/library_selection.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/library_selection_marks.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/library_mutation_operations.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/export_queue.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/export_recipe_builder.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/library_module.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_photo_list.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/album_catalog.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/ui_status_sink.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/album_section_model.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/library_display_model.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/album_thumbnail_model.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/justified_row_layout.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/library_grid_layout_model.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/classic_grid_layout.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/library_tile_layer.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/album_types.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/interaction_policy_controller.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/path_utils.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/project_handler.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/thumbnail_manager.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/thumbnail_image_provider.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/mask_thumbnail_coordinator.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/mask_thumbnail_image_provider.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/comparison_presentation_image.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_comparison_controller.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/system_icon_image_provider.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/folder_controller.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/image_controller.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/stats_engine.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/search_controller.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/search_request_worker.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/search_session.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/semantic_generation_controller.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/model_download_controller.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/folder_import_scan_model.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/import_export.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/nikon_he_recovery_controller.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/nikon_he_recovery_types.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_session_controller.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_panel_presentation.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_action_availability_model.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_curve_histogram_controller.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_eyedropper_controller.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_color_probe_model.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_inspect_cards_model.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/detail_inspect_region.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_detail_inspector.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_scope_controller.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_navigator_item.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_scope_item.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_scope_probe_markers.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_history_operation_publisher.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_adjustment_submitter.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_adjustment_models.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_history_models.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_node_controller.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_node_layout_store.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_history_commit_presentation.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_node_graph_presentation.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/shortcut_registry.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_geometry_math.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_parameter_catalog_adapter.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_lens_catalog_model.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_camera_profile_list_model.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_tone_curve_model.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_color_temp_model.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_grade_white_balance_model.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_hls_model.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_cdl_trackball_model.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_cdl_trackball_item.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_lut_adjustment_model.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_lut_encoding_model.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/lut_library_query.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/lut_library_model.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/lut_library_controller.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/browser_preview_controller.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/browser_preview_image_provider.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/lut_preview_controller.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/editor_support/modules/curve.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/editor_support/modules/color_wheel.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/editor_support/modules/hls.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/editor_support/modules/lens_calib.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/editor_support/cdl_wheel_state.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_session_pipeline_port.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_session_task_port.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_session_history_port.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_history_state_detail.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_history_shared_helpers.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_history_projection.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_history_mutation.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_history_version_refs.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_history_transfer.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_history_checkpoint.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_session_checkpoint_store.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_session_thumbnail_port.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_session_mask_asset_port.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_session_render_scheduler_port.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/presentation_registry.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/workspace_router.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/editor_behavior_preferences.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/library_behavior_preferences.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/library_view_preferences.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/raw_import_look_settings_model.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/log_folder_controller.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/adjustment_transfer_controller.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/adjustment_transfer_dialog_model.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/adjustment_transfer_list_models.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/adjustment_transfer_apply_coordinator.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/preset_list_model.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/preset_controller.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/preset_preview_controller.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/library_preset_preview_source.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/editor_support/controllers/image_controller.hpp"
)

target_include_directories(AlbumBackendLib
    PUBLIC
        "${ALCEDO_INCLUDE_ROOT}"
    PRIVATE
        "${ALCEDO_UI_SHELL_ROOT}"
        "${ALCEDO_UI_SHELL_ROOT}/album_backend"
)

target_link_libraries(AlbumBackendLib
    PUBLIC
        UiLocalization
        BackgroundTaskController
        ErrorRecordService
        # The start of main.cpp and the headless host: the Vulkan start check (#1302), the session
        # marker (#1303), and the removal of the start override of older versions (#1409).
        EditorBackendStartCheck
        EditorBackendStartState
        AgentControlOwner
        MountScanCoordinator
        DisplayProfileReadout
        EditorRhiViewport
        # The Tone Curve plot and the curve histogram owner (a PlotHistogramSource).
        EditorPlotPane
        # The editor scope controller and item analyze the presented frame through EditScope.
        EditScope
        Qt6::Quick
        Qt6::Qml
        Qt6::QuickControls2
        ProjectService
        ProjectMaintenanceService
        ImportService
        # Import defaults settings: the look of RAW history roots (#918).
        RawImportLookSettings
        ExportService
        PipelineMgmtService
        AdjustmentTransferService
        AdjustmentTransferCatalog
        # Turn Off AI Denoise of the export queue (integration plan, DN8).
        AiDenoiseHistoryWrite
        AiMaskAnalysisImage
        BrowserPreviewImage
        # The AI Mask tool runs the segmentation service and the edit session on its worker.
        AiMaskSegmentationService
        AiMaskEditSession
        AiSidecarRuntimeService
        EditorComparisonInputs
        EditorSessionService
        EditorMaskCreationController
        EditorAdjustmentPipeline
        EditorParameterCatalog
        VersionNameRules
        EditorPipelineCommandService
        EditorPanelProjection
        EditorNodeGraphDraft
        PipelineHistoryApplier
        EditorMiniGitMaterializer
        ThumbnailService
        MaskThumbnailService
        SemanticGenerationService
        SemanticInputImageService
        AiProviderProfile
        AiCredentialStore
        ModelDownloadService
        UpdateService
        LegacyBundleName
        LutLibraryService
        LutPackageService
        PresetLibraryService
        CameraProfileLibraryService
        AiModelPackageService
        AiModelDownloadTaskPublisher
        SleeveFilterService
        FSService
        AcceleratorBackend
        EditPipeline
        PipelineScheduler
        ImageLoader
        xxHash
        PreviewPerformance
)

# Canonical runtime theme tokens. DESIGN.md is the human VI spec; this library
# is the only linkable source for colors, type, and graph metrics. Bundled
# fonts/icons live here so RegisterFonts() and Q_INIT_RESOURCE share one owner.
# Do not compile app_theme.cpp into executables that already link AppTheme.
def_library(AppTheme
    SOURCES
        "${ALCEDO_UI_SHELL_ROOT}/app_theme.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/app_theme.hpp"
        "${ALCEDO_SRC_ROOT}/config/resource.qrc"
    PUBLIC_DEPS
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
)
target_compile_definitions(AppTheme PRIVATE
    ALCEDO_APP_VERSION="${PROJECT_VERSION}"
)

# Maps PipelineDocument snapshots onto pinned QuickQanava primitives. The QML
# GraphView owns the qan::Graph; this adapter owns only identity maps.
add_library(AlcedoQanGraph STATIC
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/alcedo_qan_graph.cpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/alcedo_qan_graph.hpp"
    "${ALCEDO_UI_SHELL_ROOT}/album_backend/qan_delegate_library.cpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/album_backend/qan_delegate_library.hpp"
)
target_include_directories(AlcedoQanGraph
    PUBLIC
        "${ALCEDO_INCLUDE_ROOT}"
)
target_link_libraries(AlcedoQanGraph
    PUBLIC
        AppDiagnostics
        AppTheme
        EditorNodeGraphProjection
        QuickQanava
        Qt6::Core
        Qt6::Gui
        Qt6::Qml
        Qt6::Quick
)

# The editor shell is QML-only. Widgets remains private to the album backend for
# the native project and Nikon recovery file dialogs.
target_link_libraries(AlbumBackendLib PRIVATE Qt6::Widgets)
# LibraryTileLayer (#1550): the tile material and the icons of its marks.
qt_add_shaders(AlbumBackendLib "library_tile_shaders"
    PREFIX
        "/shaders/library_tile"
    BASE
        "${ALCEDO_UI_SHELL_ROOT}/album_backend/shaders"
    GLSL
        "300es,330"
    FILES
        "${ALCEDO_UI_SHELL_ROOT}/album_backend/shaders/library_tile.vert"
        "${ALCEDO_UI_SHELL_ROOT}/album_backend/shaders/library_tile.frag"
)
target_link_libraries(AlbumBackendLib PRIVATE Qt6::Svg Qt6::GuiPrivate)
# The editor names the built-in lens profile of a fixed-lens camera for Lens Correction Auto (#960).
target_link_libraries(AlbumBackendLib PRIVATE EditRuntimeLens)
target_link_libraries(AlbumBackendLib PUBLIC AlcedoQanGraph)

# Automation command surface: JSON-RPC command registry, schema validation, the local socket
# server, the session commands, and the headless host. alcedo_main hosts it; alcedo-cli talks to
# it through AutomationProtocol.
def_library(AutomationHostLib
    SOURCES
        "${ALCEDO_UI_SHELL_ROOT}/automation/automation_json_schema.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/automation/automation_json_schema.hpp"
        "${ALCEDO_UI_SHELL_ROOT}/automation/automation_command_registry.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/automation/automation_command_registry.hpp"
        "${ALCEDO_UI_SHELL_ROOT}/automation/automation_server.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/automation/automation_server.hpp"
        "${ALCEDO_UI_SHELL_ROOT}/automation/commands/session_commands.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/automation/automation_session_commands.hpp"
        "${ALCEDO_UI_SHELL_ROOT}/automation/commands/host_commands.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/automation/automation_host_commands.hpp"
        "${ALCEDO_UI_SHELL_ROOT}/automation/automation_command_support.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/automation/automation_command_support.hpp"
        "${ALCEDO_UI_SHELL_ROOT}/automation/commands/project_commands.cpp"
        "${ALCEDO_UI_SHELL_ROOT}/automation/commands/maintenance_commands.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/automation/automation_project_commands.hpp"
        "${ALCEDO_UI_SHELL_ROOT}/automation/automation_task_tracker.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/automation/automation_task_tracker.hpp"
        "${ALCEDO_UI_SHELL_ROOT}/automation/commands/task_commands.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/automation/automation_task_commands.hpp"
        "${ALCEDO_UI_SHELL_ROOT}/automation/commands/library_commands.cpp"
        "${ALCEDO_UI_SHELL_ROOT}/automation/commands/mount_commands.cpp"
        "${ALCEDO_UI_SHELL_ROOT}/automation/commands/folder_commands.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/automation/automation_library_commands.hpp"
        "${ALCEDO_UI_SHELL_ROOT}/automation/commands/export_commands.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/automation/automation_export_commands.hpp"
        "${ALCEDO_UI_SHELL_ROOT}/automation/commands/denoise_commands.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/automation/automation_denoise_commands.hpp"
        "${ALCEDO_UI_SHELL_ROOT}/automation/commands/label_commands.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/automation/automation_label_commands.hpp"
        "${ALCEDO_UI_SHELL_ROOT}/automation/commands/search_commands.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/automation/automation_search_commands.hpp"
        "${ALCEDO_UI_SHELL_ROOT}/automation/commands/lut_commands.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/automation/automation_lut_commands.hpp"
        "${ALCEDO_UI_SHELL_ROOT}/automation/commands/curve_commands.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/automation/automation_curve_commands.hpp"
        "${ALCEDO_UI_SHELL_ROOT}/automation/commands/film_commands.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/automation/automation_film_commands.hpp"
        "${ALCEDO_UI_SHELL_ROOT}/automation/commands/editor_commands.cpp"
        "${ALCEDO_UI_SHELL_ROOT}/automation/commands/render_commands.cpp"
        "${ALCEDO_UI_SHELL_ROOT}/automation/commands/version_commands.cpp"
        "${ALCEDO_UI_SHELL_ROOT}/automation/commands/node_commands.cpp"
        "${ALCEDO_UI_SHELL_ROOT}/automation/commands/adjustment_commands.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/automation/automation_adjustment_commands.hpp"
        "${ALCEDO_UI_SHELL_ROOT}/automation/commands/preset_commands.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/automation/automation_preset_commands.hpp"
        "${ALCEDO_UI_SHELL_ROOT}/automation/automation_agent_paste.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/automation/automation_agent_paste.hpp"
        "${ALCEDO_UI_SHELL_ROOT}/automation/automation_editor_operation.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/automation/automation_editor_operation.hpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/automation/automation_editor_commands.hpp"
        "${ALCEDO_UI_SHELL_ROOT}/automation/automation_editor_notifier.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/automation/automation_editor_notifier.hpp"
        "${ALCEDO_UI_SHELL_ROOT}/automation/headless_frame_sink.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/automation/headless_frame_sink.hpp"
        "${ALCEDO_UI_SHELL_ROOT}/automation/commands/control_commands.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/automation/automation_control_commands.hpp"
        "${ALCEDO_UI_SHELL_ROOT}/automation/automation_host_session.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/automation/automation_host_session.hpp"
        "${ALCEDO_UI_SHELL_ROOT}/automation/headless_host.cpp"
        "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/automation/headless_host.hpp"
    PUBLIC_DEPS
        AutomationProtocol
        AlbumBackendLib
        EditRuntimeFilm
        Qt6::Core
        Qt6::Network
    PRIVATE_DEPS
        AppDiagnostics
        TimeProvider
)

set(ALCEDO_MAIN_SOURCES
    "${ALCEDO_UI_SHELL_ROOT}/main.cpp"
    "${ALCEDO_UI_SHELL_ROOT}/application_module_qml_types.cpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/application_module_qml_types.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/i18n.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/language_manager.hpp"
)
if(WIN32)
    list(APPEND ALCEDO_MAIN_SOURCES
        "${ALCEDO_UI_SHELL_ROOT}/windows_frameless_window.cpp"
        "${ALCEDO_UI_SHELL_ROOT}/windows_frameless_window.hpp"
    )
    configure_file(
        "${ALCEDO_SRC_ROOT}/config/ICON/alcedo_version.rc.in"
        "${CMAKE_CURRENT_BINARY_DIR}/alcedo_version.rc"
        @ONLY
    )
    list(APPEND ALCEDO_MAIN_SOURCES "${CMAKE_CURRENT_BINARY_DIR}/alcedo_version.rc")
endif()
if(APPLE)
    list(APPEND ALCEDO_MAIN_SOURCES
        "${ALCEDO_UI_SHELL_ROOT}/macos_frameless_window.mm"
        "${ALCEDO_UI_SHELL_ROOT}/macos_frameless_window.hpp"
    )
    set_source_files_properties(
        "${ALCEDO_UI_SHELL_ROOT}/macos_frameless_window.mm"
        PROPERTIES LANGUAGE OBJCXX
    )
endif()
if(APPLE AND ALCEDO_MACOS_BUNDLE)
    add_executable(alcedo_main MACOSX_BUNDLE ${ALCEDO_MAIN_SOURCES})
else()
    add_executable(alcedo_main ${ALCEDO_MAIN_SOURCES})
endif()
if(ALCEDO_VULKAN_ENABLED)
    # The Vulkan renderers read the kernel modules and inventories of the build folder
    # (ALCEDO_VULKAN_KERNEL_BUILD_ROOT); without them every Vulkan render fails with "the kernel
    # ... is not in the kernel inventory".
    add_dependencies(alcedo_main AlcedoVulkanKernels)
endif()

add_executable(alcedo_update_installer
    "${ALCEDO_SRC_ROOT}/app/update_installer_main.cpp"
)
target_link_libraries(alcedo_update_installer PRIVATE Qt6::Core)
if(WIN32)
    target_link_libraries(alcedo_update_installer PRIVATE UpdateInstallerWindows)
endif()
set_target_properties(alcedo_update_installer PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${ALCEDO_BINARY_ROOT}"
)
if(APPLE)
    set_property(TARGET alcedo_update_installer APPEND PROPERTY
        INSTALL_RPATH "@loader_path/../Frameworks")
endif()
alcedo_copy_linked_runtime_dlls(alcedo_update_installer)

add_executable(alcedo_update_signer
    "${ALCEDO_SRC_ROOT}/app/update_signer_main.cpp"
)
target_link_libraries(alcedo_update_signer PRIVATE Qt6::Core unofficial::ed25519::ed25519)
set_target_properties(alcedo_update_signer PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${ALCEDO_BINARY_ROOT}"
)
alcedo_copy_linked_runtime_dlls(alcedo_update_signer)

if(WIN32)
    # Keep the development executable at the historical, stable location.
    # CMake Tools and developers launching from the build tree must use the
    # same executable that receives the first-party CUDA runtime DLLs.
    set_target_properties(alcedo_main PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${ALCEDO_BINARY_ROOT}"
    )

    # Ship as a GUI-subsystem app so launching Alcedo does not pop a console
    # window. Redirected stdout/stderr (e.g. --verify-qml-imports in
    # verify_windows_install_tree.ps1) still work. Keep the standard main()
    # entry point instead of WinMain. Developers who want a console for logs
    # can configure with -DALCEDO_WINDOWS_CONSOLE=ON.
    option(ALCEDO_WINDOWS_CONSOLE "Build alcedo_main as a console-subsystem app" OFF)
    if(NOT ALCEDO_WINDOWS_CONSOLE)
        set_target_properties(alcedo_main PROPERTIES WIN32_EXECUTABLE ON)
        if(MSVC)
            target_link_options(alcedo_main PRIVATE "/ENTRY:mainCRTStartup")
        endif()
    endif()

    # Make the build-tree executable directly runnable without a shell-specific
    # Qt environment. Packaging generates its own deployment configuration.
    get_filename_component(_alcedo_qt_runtime_prefix
        "${Qt6_DIR}/../../.." ABSOLUTE
    )
    file(GENERATE
        OUTPUT "${ALCEDO_BINARY_ROOT}/qt.conf"
        CONTENT
"[Paths]
Prefix = ${_alcedo_qt_runtime_prefix}
Plugins = plugins
QmlImports = qml
"
    )
endif()

if(APPLE)
    # App icon: the AltRaw Porcelain package (config/ICON/AltRaw-Porcelain/README.md). The
    # package is made by hand; the build copies and compiles it and never scales one image.
    #
    # - Assets.car, named by CFBundleIconName: actool compiles the Icon Composer package
    #   macOS/26/AltRaw.icon. macOS 26 and later draw its layers (Liquid Glass, Default, Dark,
    #   Clear, Tinted).
    # - CFBundleIconFile: the Classic ICNS, a hand-made set with its own margin and shadow. It is
    #   also the DMG volume icon (CPACK_PACKAGE_ICON in the root CMakeLists.txt).
    #
    # actool 26.3 also writes flat images of the .icon into Assets.car for older systems (also
    # with --minimum-deployment-target 26.0). An appiconset of the same name given with the .icon
    # is dropped in either input order, and a .icon inside the .xcassets is ignored, so no actool
    # input gives macOS 15 the Classic images and macOS 26 the layers. macOS 13 to 15 therefore
    # show the flat images of the .icon through CFBundleIconName; the Classic ICNS is the icon
    # wherever Assets.car is not read. actool also writes a 16 and 128 pt AltRaw.icns; the build
    # does not use it.
    #
    # Resource names: "AltRaw" never named a shipped icon. Launch Services caches icons by bundle
    # and resource identity; reusing alcedo_icon.icns kept the bird, and reusing
    # alcedo_studio_or.icns kept the OR mark after the AO refresh.
    set(ALCEDO_MAIN_ICON_NAME "AltRaw")
    set(ALCEDO_MAIN_ICON_SOURCE_DIR "${ALCEDO_SRC_ROOT}/config/ICON/AltRaw-Porcelain/macOS")
    set(ALCEDO_MAIN_ICON_BUILD_DIR "${ALCEDO_BINARY_ROOT}/app_icon")
    set(ALCEDO_MAIN_ICON_ICNS_SRC "${ALCEDO_MAIN_ICON_SOURCE_DIR}/Classic/AltRaw.icns")
    set(ALCEDO_MAIN_ICON_ICNS "${ALCEDO_MAIN_ICON_BUILD_DIR}/${ALCEDO_MAIN_ICON_NAME}.icns")
    add_custom_command(
        OUTPUT "${ALCEDO_MAIN_ICON_ICNS}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${ALCEDO_MAIN_ICON_ICNS_SRC}"
            "${ALCEDO_MAIN_ICON_ICNS}"
        DEPENDS "${ALCEDO_MAIN_ICON_ICNS_SRC}"
        COMMENT "Staging the Classic macOS app icon"
        VERBATIM
    )
    set(ALCEDO_MAIN_ICON_RESOURCES "${ALCEDO_MAIN_ICON_ICNS}")
    # Info.plist.in writes this text; it stays empty when there is no Assets.car.
    set(ALCEDO_MAIN_ICON_NAME_PLIST_ENTRY "")

    if(ALCEDO_MACOS_BUNDLE)
        # Icon Composer packages need the actool of Xcode 26 or later. An older actool fails on
        # them; the bundle then has only the Classic ICNS, and verify_macos_install_tree.sh
        # rejects the package.
        execute_process(
            COMMAND xcrun --find actool
            OUTPUT_VARIABLE ALCEDO_ACTOOL_EXECUTABLE
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET
            RESULT_VARIABLE _alcedo_actool_find_result
        )
        set(_alcedo_actool_major 0)
        if(_alcedo_actool_find_result EQUAL 0 AND EXISTS "${ALCEDO_ACTOOL_EXECUTABLE}")
            execute_process(
                COMMAND "${ALCEDO_ACTOOL_EXECUTABLE}" --version
                OUTPUT_VARIABLE _alcedo_actool_version
                ERROR_QUIET
            )
            if(_alcedo_actool_version MATCHES
               "<key>short-bundle-version</key>[ \t\r\n]*<string>([0-9]+)")
                set(_alcedo_actool_major "${CMAKE_MATCH_1}")
            endif()
        endif()

        if(_alcedo_actool_major GREATER_EQUAL 26)
            set(_alcedo_icon_package "${ALCEDO_MAIN_ICON_SOURCE_DIR}/26/${ALCEDO_MAIN_ICON_NAME}.icon")
            file(GLOB_RECURSE _alcedo_icon_package_files CONFIGURE_DEPENDS
                "${_alcedo_icon_package}/*")
            set(_alcedo_actool_stage "${ALCEDO_MAIN_ICON_BUILD_DIR}/actool")
            set(ALCEDO_MAIN_ICON_CAR "${ALCEDO_MAIN_ICON_BUILD_DIR}/Assets.car")
            add_custom_command(
                OUTPUT "${ALCEDO_MAIN_ICON_CAR}"
                COMMAND ${CMAKE_COMMAND} -E rm -rf "${_alcedo_actool_stage}"
                COMMAND ${CMAKE_COMMAND} -E make_directory "${_alcedo_actool_stage}"
                COMMAND "${ALCEDO_ACTOOL_EXECUTABLE}" "${_alcedo_icon_package}"
                    --compile "${_alcedo_actool_stage}"
                    --app-icon "${ALCEDO_MAIN_ICON_NAME}"
                    --output-partial-info-plist "${_alcedo_actool_stage}/partial.plist"
                    --platform macosx
                    --target-device mac
                    --minimum-deployment-target "${CMAKE_OSX_DEPLOYMENT_TARGET}"
                    --errors --warnings --output-format human-readable-text
                # actool can report a problem and exit 0; the copy fails when it wrote no catalog.
                COMMAND ${CMAKE_COMMAND} -E copy
                    "${_alcedo_actool_stage}/Assets.car"
                    "${ALCEDO_MAIN_ICON_CAR}"
                DEPENDS ${_alcedo_icon_package_files}
                COMMENT "Compiling the macOS 26 app icon (Icon Composer) with actool"
                VERBATIM
            )
            list(APPEND ALCEDO_MAIN_ICON_RESOURCES "${ALCEDO_MAIN_ICON_CAR}")
            set(ALCEDO_MAIN_ICON_NAME_PLIST_ENTRY
                "<key>CFBundleIconName</key>\n\t<string>${ALCEDO_MAIN_ICON_NAME}</string>")
        else()
            message(WARNING
                "actool of Xcode 26 or later not found (xcrun --find actool: "
                "'${ALCEDO_ACTOOL_EXECUTABLE}', major version ${_alcedo_actool_major}). The app "
                "bundle gets only the Classic ICNS, and macOS 26 shows it in a system frame "
                "instead of the layered icon. Select Xcode 26 with xcode-select for packages.")
        endif()
    endif()

    add_custom_target(AlcedoStudioMainIcon DEPENDS ${ALCEDO_MAIN_ICON_RESOURCES})
    add_dependencies(alcedo_main AlcedoStudioMainIcon)
    set_source_files_properties(${ALCEDO_MAIN_ICON_RESOURCES} PROPERTIES
        MACOSX_PACKAGE_LOCATION "Resources"
    )
    target_sources(alcedo_main PRIVATE ${ALCEDO_MAIN_ICON_RESOURCES})
    # Info.plist.in is the Qt app template with CFBundleIconName added.
    set_target_properties(alcedo_main PROPERTIES
        MACOSX_BUNDLE_ICON_FILE "${ALCEDO_MAIN_ICON_NAME}.icns"
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/Info.plist.in"
    )
endif()

if(WIN32)
    # MSVC merges a .manifest source into the default linker manifest.
    target_sources(alcedo_main PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/alcedo_main.manifest")

    # App icon: the hand-made ICO of the AltRaw Porcelain package
    # (config/ICON/AltRaw-Porcelain/README.md). Explorer, Start Menu, and desktop shortcuts
    # read the PE RT_ICON resource compiled from alcedo_main.rc; the window and taskbar icon is
    # the PNG set in Qt RCC (main.cpp), the same pixels as the ICO frames.
    set(ALCEDO_MAIN_ICON_ICO "${ALCEDO_SRC_ROOT}/config/ICON/AltRaw-Porcelain/Windows/AltRaw.ico")
    set(ALCEDO_MAIN_ICON_RC "${ALCEDO_SRC_ROOT}/config/ICON/alcedo_main.rc")
    if(EXISTS "${ALCEDO_MAIN_ICON_RC}" AND EXISTS "${ALCEDO_MAIN_ICON_ICO}")
        # rc.exe only lists the .rc as a compile input. Without OBJECT_DEPENDS,
        # incrementally packaged builds keep the previous .res and ship the
        # retired mark after the ICO is refreshed.
        set_source_files_properties("${ALCEDO_MAIN_ICON_RC}" PROPERTIES
            OBJECT_DEPENDS "${ALCEDO_MAIN_ICON_ICO}"
        )
        set_property(DIRECTORY APPEND PROPERTY
            CMAKE_CONFIGURE_DEPENDS "${ALCEDO_MAIN_ICON_ICO}"
        )
        target_sources(alcedo_main PRIVATE
            "${ALCEDO_MAIN_ICON_RC}"
            "${ALCEDO_MAIN_ICON_ICO}"
        )
        set_source_files_properties("${ALCEDO_MAIN_ICON_ICO}" PROPERTIES
            HEADER_FILE_ONLY TRUE
        )
        # Sidecar of the NSIS Start Menu, desktop, and pinned taskbar shortcuts. Explorer caches
        # icons by file path and index, so each new mark gets a new file name: the shortcuts
        # then name a path that has no cached image after an in-place upgrade. The name is also
        # in the root CMakeLists.txt (NSIS) and scripts/verify_windows_install_tree.ps1.
        install(FILES "${ALCEDO_MAIN_ICON_ICO}"
            DESTINATION "${CMAKE_INSTALL_BINDIR}"
            RENAME "altraw_porcelain.ico"
        )
        add_custom_command(TARGET alcedo_main POST_BUILD
            COMMAND powershell -NoProfile -ExecutionPolicy Bypass
                -File "${CMAKE_SOURCE_DIR}/scripts/verify_windows_exe_icon.ps1"
                -Exe "$<TARGET_FILE:alcedo_main>"
                -Ico "${ALCEDO_MAIN_ICON_ICO}"
            COMMENT "Verifying the alcedo_main.exe PE icon against the Porcelain ICO"
            VERBATIM
        )
    else()
        message(WARNING
            "Windows app icon resource not found: ${ALCEDO_MAIN_ICON_RC} / "
            "${ALCEDO_MAIN_ICON_ICO}")
    endif()
endif()

target_include_directories(alcedo_main
    PRIVATE
        "${ALCEDO_INCLUDE_ROOT}"
        "${ALCEDO_UI_SHELL_ROOT}"
        "${ALCEDO_UI_SHELL_ROOT}/album_backend"
)

target_link_libraries(alcedo_main
    PRIVATE
        AlbumBackendLib
        AutomationHostLib
        AppDiagnostics
        UiLocalization
        QuickQanava
        QuickQanavaplugin
        Qt6::Quick
        Qt6::Qml
        Qt6::QuickControls2
        Qt6::QuickDialogs2
        # QApplication remains the process host; this is not an editor dependency.
        Qt6::Widgets
        Qt6::Svg
        Qt6::QuickEffects
)
if(WIN32)
    target_link_libraries(alcedo_main PRIVATE dwmapi user32)
endif()
if(APPLE)
    target_link_libraries(alcedo_main PRIVATE "-framework AppKit")
endif()
target_compile_definitions(alcedo_main PRIVATE
    ALCEDO_APP_VERSION="${PROJECT_VERSION}"
)

alcedo_copy_linked_runtime_dlls(alcedo_main)

set(ALCEDO_MAIN_QML_MODULE_OPTIONS)
if(NOT ALCEDO_GENERATE_QMLTYPES)
    list(APPEND ALCEDO_MAIN_QML_MODULE_OPTIONS NO_GENERATE_QMLTYPES)
endif()

set(ALCEDO_MAIN_QML_FILES
    "${ALCEDO_UI_SHELL_ROOT}/qml/Main.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/TopToolbar.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/WindowBackdropDragArea.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/WindowCaptionButtons.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/WindowCaptionLayer.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/InspectorToggleButton.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/WindowResizeHandles.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/NotificationSnackbar.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/DeleteConfirmDialog.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/BlurredOverlay.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/AcceleratorPreparationOverlay.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/ProjectLoadingOverlay.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/ImportProgressOverlay.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/SelectionState.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/ImageActionsController.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/WindowAnimations.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/ProjectLaunchController.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/ShellSignals.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/AppDialogs.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorCloseConfirmDialog.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/ExportInspectorPanel.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/ExportNamingEditor.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/ExportPresetPicker.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/ThemedProgressBar.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/AdjustmentTransferDialog.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/AdjustmentTransferVersionPane.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/AdjustmentTransferNodePane.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/AdjustmentTransferItemPane.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/SettingDialog.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/ColorLabelNamesEditor.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/RawImportLookSettingsSection.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/KeyboardSettingsPanel.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/ShortcutCaptureField.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/WelcomeDialog.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/SkeletonBlock.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/StaggeredGridLoader.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/StaggeredGridMark.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/WelcomeActionButton.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/WelcomeCoverMosaic.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/WelcomeNewProjectForm.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/WelcomeProjectOverview.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/WelcomeProjectPreviewAdapter.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/WelcomeRecentProjectList.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/UpdateNotice.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/UpdatesSettingsPanel.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/LutSettingsPanel.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/CameraProfileFolderTile.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/PresetSettingsSection.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/DisplayProfileTile.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/AiModelsSettingsPanel.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/AiModelDownloadStatementDialog.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/PackageCard.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/BentoTile.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/CountTile.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/LegendItem.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/SplitBar.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/SystemActionButton.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/CacheSettingsPanel.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/NikonHeRecoveryDialog.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/SemanticGenerationDialog.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/DialogActionButton.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/ThemeCheckBox.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/ImportFolderChoiceCard.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/ImportFolderChoiceCards.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/ImportFolderDialog.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/ImportFolderFlow.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/CollectionPickerTree.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/ThemeSwitch.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/IconButton.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/FolderPathField.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/IconActionButton.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/BrowserSearchField.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/BrowserViewModeToggle.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/BrowserPreviewThumb.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorRailButton.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/RegisteredShortcut.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/SlidingIconNav.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/CollapsibleSection.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/SegmentedCardSwitcher.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/SemanticGenerationSettingsPanel.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/AiProviderSettingsPanel.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/SavedAiKeysReminder.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/SeveritySegmentedSlider.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/util/SearchComboBox.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/AboutPage.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/ImportProgressRing.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/InspectorPanel.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/AlbumInspectorPanel.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/InspectorFieldActions.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/InspectorSection.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/AlbumSectionView.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/ImageInspectorPanel.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/CollectionsPanel.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/CollectionsRail.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/AlcedoScrollBar.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/CollectionTree.js"
    "${ALCEDO_UI_SHELL_ROOT}/qml/ColorLabelNames.js"
    "${ALCEDO_UI_SHELL_ROOT}/qml/DataFormat.js"
    "${ALCEDO_UI_SHELL_ROOT}/qml/FileDrop.js"
    "${ALCEDO_UI_SHELL_ROOT}/qml/SearchPalette.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/StatsCard.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/DateCalendar.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/DateCommitGraph.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/DateFilterSection.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/StarRatingFilter.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/AppContextMenu.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/AppMenuItem.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/AppIconMenuItem.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/AppMenuSeparator.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/ImageContextMenu.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/PhotoStackDisclosure.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/PhotoStackActions.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/ThumbnailGridView.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/ThumbnailStarRating.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/ThumbnailEditMark.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/ThumbnailColorLabelDots.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/SourceChangedThumbnailIcon.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/JustifiedThumbnailTile.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/ClassicThumbnailCard.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/LibraryPhotoTileLayer.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/BackgroundTaskBar.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/BackendErrorDialog.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/BackgroundTasksDialog.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/ProjectMaintenanceDialog.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/AgentSessionCard.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/RotatingTaskBorder.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/WorkspaceHost.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/LibraryWorkspace.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/LibraryInspectorActions.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/LibraryMarksControl.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/LibraryFolderSection.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/ColorLabelFilterChips.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorWorkspace.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorWorkspaceNavigation.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorSaveRecoveryBar.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorAdjustmentTransferActions.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorFilmstrip.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorFilmstripThumbnailCard.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorWorkspaceRail.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorHistoryTransactionsPanel.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorHistoryTransactionEntry.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorHistoryRootEntry.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorHistoryCommitGraphNode.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorVersionsPanel.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorPresetsSection.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/PresetBrowser.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/PresetTile.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/DropGuideOverlay.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/ApplyPresetDialog.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorComparisonView.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorComparisonPanel.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorAdjustmentStack.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorAdjustmentHeader.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/LockedNodeMaskPromptDialog.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorDragSlider.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorWhiteBalanceSection.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorCameraProfileSection.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorWhiteBalanceSliders.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorInfoHint.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorPostProcessPanel.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorMasksContextPanel.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorMaskRangeSection.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/RangeSelectorBar.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorAiDenoiseErrorCard.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorRenderProgress.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/ViewportRenderAlert.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorAiMaskPanel.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorInspectCards.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorInspectCard.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorInspectNavigatorBody.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorDetailView.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorDetailPanel.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorDetailControls.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorInspectRegionBox.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorInspectScopeBody.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorInspectPhotoStrip.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorPanelResizeHandle.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorColorProbeMarkers.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorColorProbeReadout.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/KeyCap.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/KeyCapCombo.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorTonePanel.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorToneCurveSection.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorLookPanel.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorHlsHueMap.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorHlsRailGradient.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorLutBrowserPanel.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorLutResultCard.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/AlertBadge.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorLutControlPanel.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorDisplayTransformPanel.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorGeometryPanel.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorRawDecodePanel.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/LensCatalogPicker.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/FilmStockPicker.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/FilmSwatch.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorNodeDelegate.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorEndpointNodeDelegate.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorNodeMaskDrawer.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorNodeMaskTypeRow.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorNodePortDelegate.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorNodePortDock.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorNodeEdgeDelegate.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorNodesPanel.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorMaskGroupsPanel.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorMaskGroupDelegate.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorMaskGroupMaskRow.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorLayerIconButton.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/EditorAiMaskTile.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/AdjustmentSlider.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/AlcedoSlider.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/LoadingSpinner.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/AdjustmentField.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/AdjustmentToggle.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/AdjustmentCombo.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/SearchableAdjustmentCombo.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/AdjustmentGroup.qml"
    "${ALCEDO_UI_SHELL_ROOT}/qml/AdjustmentResetButton.qml"
)
set(ALCEDO_MAIN_QML_RESOURCES
    "${ALCEDO_UI_SHELL_ROOT}/qml/util/qmldir"
    # Compiled from qml/shaders/staggered_grid_mark.frag (see that file); committed so QML loaded
    # from the source tree finds it too.
    "${ALCEDO_UI_SHELL_ROOT}/qml/shaders/staggered_grid_mark.frag.qsb"
)
foreach(ALCEDO_MAIN_QML_FILE IN LISTS ALCEDO_MAIN_QML_FILES ALCEDO_MAIN_QML_RESOURCES)
    file(RELATIVE_PATH ALCEDO_MAIN_QML_ALIAS "${ALCEDO_UI_SHELL_ROOT}" "${ALCEDO_MAIN_QML_FILE}")
    set_source_files_properties("${ALCEDO_MAIN_QML_FILE}"
        PROPERTIES QT_RESOURCE_ALIAS "${ALCEDO_MAIN_QML_ALIAS}"
    )
endforeach()

# QML module only. Fonts/icons are owned by AppTheme (resource.qrc).
add_library(AlcedoMainQml STATIC
    "${ALCEDO_UI_SHELL_ROOT}/alcedo_main_qml_module.cpp"
)
target_include_directories(AlcedoMainQml PUBLIC "${ALCEDO_INCLUDE_ROOT}")
target_link_libraries(AlcedoMainQml
    PUBLIC
        Qt6::Core
        Qt6::Gui
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickDialogs2
        Qt6::QuickEffects
        Qt6::Svg
)

set(QT_QML_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
qt_add_qml_module(AlcedoMainQml
    URI Alcedo.Main
    VERSION 1.0
    ${ALCEDO_MAIN_QML_MODULE_OPTIONS}
    QML_FILES ${ALCEDO_MAIN_QML_FILES}
    RESOURCES ${ALCEDO_MAIN_QML_RESOURCES}
)
set_target_properties(AlcedoMainQml PROPERTIES
    QT_QMLCACHEGEN_ARGUMENTS "--only-bytecode"
    QT_QML_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/Alcedo/Main"
)

if(COMMAND qt_finalize_target)
    qt_finalize_target(AlcedoMainQml)
endif()

target_link_libraries(alcedo_main PRIVATE AlcedoMainQml AlcedoMainQmlplugin)

set(ALCEDO_TEST_HOST_SOURCES
    "${ALCEDO_UI_ROOT}/alcedo_studio_test_host/main.cpp"
    "${ALCEDO_UI_ROOT}/alcedo_studio_test_host/probe_json.cpp"
    "${ALCEDO_UI_ROOT}/alcedo_studio_test_host/probe_json.hpp"
    "${ALCEDO_UI_ROOT}/alcedo_studio_test_host/probe_item_tree.cpp"
    "${ALCEDO_UI_ROOT}/alcedo_studio_test_host/probe_item_tree.hpp"
    "${ALCEDO_UI_ROOT}/alcedo_studio_test_host/probe_input_injector.cpp"
    "${ALCEDO_UI_ROOT}/alcedo_studio_test_host/probe_input_injector.hpp"
    "${ALCEDO_UI_ROOT}/alcedo_studio_test_host/probe_property_wait.cpp"
    "${ALCEDO_UI_ROOT}/alcedo_studio_test_host/probe_property_wait.hpp"
    "${ALCEDO_UI_ROOT}/alcedo_studio_test_host/test_probe.cpp"
    "${ALCEDO_UI_ROOT}/alcedo_studio_test_host/test_probe.hpp"
    "${ALCEDO_UI_SHELL_ROOT}/application_module_qml_types.cpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/application_module_qml_types.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/i18n.hpp"
    "${ALCEDO_INCLUDE_ROOT}/ui/alcedo_main/language_manager.hpp"
)
add_executable(alcedo_studio_test_host ${ALCEDO_TEST_HOST_SOURCES})
set_target_properties(alcedo_studio_test_host PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${ALCEDO_BINARY_ROOT}"
)
target_include_directories(alcedo_studio_test_host
    PRIVATE
        "${ALCEDO_INCLUDE_ROOT}"
        "${ALCEDO_UI_ROOT}/alcedo_studio_test_host"
        "${ALCEDO_UI_SHELL_ROOT}"
        "${ALCEDO_UI_SHELL_ROOT}/album_backend"
)
target_link_libraries(alcedo_studio_test_host
    PRIVATE
        AlbumBackendLib
        QuickQanava
        QuickQanavaplugin
        AlcedoMainQml
        AlcedoMainQmlplugin
        UiLocalization
        Qt6::Quick
        Qt6::Qml
        Qt6::QuickControls2
        Qt6::QuickDialogs2
        Qt6::Widgets
        Qt6::Network
        Qt6::Svg
        Qt6::QuickEffects
)
alcedo_copy_linked_runtime_dlls(alcedo_studio_test_host)
if(COMMAND qt_finalize_target)
    qt_finalize_target(alcedo_studio_test_host)
elseif(COMMAND qt_finalize_executable)
    qt_finalize_executable(alcedo_studio_test_host)
endif()
if(COMMAND qt_import_qml_plugins)
    qt_import_qml_plugins(alcedo_main)
    qt_import_qml_plugins(alcedo_studio_test_host)
endif()

if(APPLE)
    set_target_properties(alcedo_main PROPERTIES
        MACOSX_BUNDLE ${ALCEDO_MACOS_BUNDLE}
        MACOSX_BUNDLE_BUNDLE_NAME "${ALCEDO_MACOS_PRODUCT_NAME}"
        MACOSX_BUNDLE_GUI_IDENTIFIER "${ALCEDO_MACOS_BUNDLE_IDENTIFIER}"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
        MACOSX_BUNDLE_BUNDLE_VERSION "${ALCEDO_BUILD_NUMBER}"
    )
endif()

set(ALCEDO_TRANSLATION_TS_FILES
    "${ALCEDO_UI_SHELL_ROOT}/i18n/alcedo_main_en.ts"
    "${ALCEDO_UI_SHELL_ROOT}/i18n/alcedo_main_zh_CN.ts"
)

qt_add_translations(TARGETS alcedo_main
    SOURCE_TARGETS
        alcedo_main
        AlbumBackendLib
        UiLocalization
        UpdateService
    # QML_FILES are embedded by qt_add_qml_module(), but are not guaranteed to
    # be visible to lupdate through SOURCE_TARGETS when the module is changed
    # without a full configure. Keep this list derived from the QML module list
    # above so every user-visible qsTr() call is part of the normal update flow.
    SOURCES
        ${ALCEDO_MAIN_QML_FILES}
    TS_FILES
        ${ALCEDO_TRANSLATION_TS_FILES}
    LUPDATE_TARGET
        alcedo_main_lupdate
    LRELEASE_TARGET
        alcedo_main_lrelease
    LUPDATE_OPTIONS
        -no-obsolete
        -locations relative
    RESOURCE_PREFIX
        "/i18n"
    QM_OUTPUT_DIRECTORY
        "${ALCEDO_BINARY_ROOT}"
)

if(COMMAND qt_finalize_target)
    qt_finalize_target(alcedo_main)
elseif(COMMAND qt_finalize_executable)
    qt_finalize_executable(alcedo_main)
endif()

target_compile_definitions(alcedo_main PRIVATE
    ALCEDO_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
target_link_libraries(alcedo_main PRIVATE AlcedoVersion)

if(DEFINED ALCEDO_LENSFUN_LIBRARY_DIR AND NOT "${ALCEDO_LENSFUN_LIBRARY_DIR}" STREQUAL "")
    set_property(TARGET alcedo_main APPEND PROPERTY BUILD_RPATH "${ALCEDO_LENSFUN_LIBRARY_DIR}")
endif()

set(ALCEDO_MIND_SOURCE_DIR "${CMAKE_SOURCE_DIR}/rust/puerh_mind"
    CACHE INTERNAL "Alcedo semantic sidecar source directory.")
set(ALCEDO_MIND_BUILD_PROFILE "release"
    CACHE INTERNAL "Alcedo semantic sidecar cargo profile.")
set(ALCEDO_MIND_TARGET_DIR "${ALCEDO_MIND_SOURCE_DIR}/target/${ALCEDO_MIND_BUILD_PROFILE}"
    CACHE INTERNAL "Alcedo semantic sidecar cargo target directory.")
option(ALCEDO_BUILD_SEMANTIC_SIDECAR
    "Build and copy the Rust semantic runtime sidecar next to alcedo_main."
    ON)

if(WIN32)
    set(ALCEDO_MIND_EXE_NAME "alcedo_mind.exe"
        CACHE INTERNAL "Alcedo semantic sidecar executable name.")
else()
    set(ALCEDO_MIND_EXE_NAME "alcedo_mind"
        CACHE INTERNAL "Alcedo semantic sidecar executable name.")
endif()

set(ALCEDO_MIND_BINARY "${ALCEDO_MIND_TARGET_DIR}/${ALCEDO_MIND_EXE_NAME}"
    CACHE INTERNAL "Alcedo semantic sidecar executable path.")

if(ALCEDO_BUILD_SEMANTIC_SIDECAR)
    set(ALCEDO_MIND_CARGO_MSVC "${ALCEDO_MIND_SOURCE_DIR}/script/cargo_msvc.cmd")
    if(WIN32)
        if(NOT EXISTS "${ALCEDO_MIND_CARGO_MSVC}")
            message(FATAL_ERROR "Semantic sidecar MSVC cargo wrapper was not found: ${ALCEDO_MIND_CARGO_MSVC}")
        endif()
        set(ALCEDO_MIND_CARGO_COMMAND "${ALCEDO_MIND_CARGO_MSVC}" build --release)
    else()
        find_program(ALCEDO_CARGO_EXECUTABLE NAMES cargo REQUIRED)
        set(ALCEDO_MIND_CARGO_COMMAND "${ALCEDO_CARGO_EXECUTABLE}" build --release)
    endif()

    file(GLOB_RECURSE ALCEDO_MIND_RUST_SOURCES CONFIGURE_DEPENDS
        "${ALCEDO_MIND_SOURCE_DIR}/src/*.rs"
    )
    file(GLOB ALCEDO_MIND_PROTO_FILES CONFIGURE_DEPENDS
        "${ALCEDO_MIND_SOURCE_DIR}/proto/*.proto"
    )

    set(ALCEDO_MIND_BYPRODUCTS "${ALCEDO_MIND_BINARY}")
    if(WIN32)
        list(APPEND ALCEDO_MIND_BYPRODUCTS "${ALCEDO_MIND_TARGET_DIR}/DirectML.dll")
    endif()

    set(ALCEDO_MIND_BUILD_STAMP "${ALCEDO_BINARY_ROOT}/alcedo_mind_sidecar.stamp")
    add_custom_command(
        OUTPUT "${ALCEDO_MIND_BUILD_STAMP}"
        COMMAND ${ALCEDO_MIND_CARGO_COMMAND}
        COMMAND ${CMAKE_COMMAND} -E touch "${ALCEDO_MIND_BUILD_STAMP}"
        WORKING_DIRECTORY "${ALCEDO_MIND_SOURCE_DIR}"
        DEPENDS
            "${ALCEDO_MIND_SOURCE_DIR}/Cargo.toml"
            "${ALCEDO_MIND_SOURCE_DIR}/Cargo.lock"
            "${ALCEDO_MIND_SOURCE_DIR}/build.rs"
            ${ALCEDO_MIND_RUST_SOURCES}
            ${ALCEDO_MIND_PROTO_FILES}
        BYPRODUCTS ${ALCEDO_MIND_BYPRODUCTS}
        COMMENT "Building semantic runtime sidecar"
        VERBATIM
        USES_TERMINAL
    )
    add_custom_target(alcedo_mind_sidecar DEPENDS "${ALCEDO_MIND_BUILD_STAMP}")
    add_dependencies(alcedo_main alcedo_mind_sidecar)
endif()

set(ALCEDO_MAIN_FONT_SRC "${ALCEDO_SRC_ROOT}/config/fonts/main_Inter.ttf")
set(ALCEDO_MAIN_ZH_FONT_SRC "${ALCEDO_SRC_ROOT}/config/fonts/main_NotoSans_zh.ttf")
if(APPLE AND ALCEDO_MACOS_BUNDLE)
    add_custom_command(TARGET alcedo_main POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_BUNDLE_CONTENT_DIR:alcedo_main>/MacOS/fonts"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${ALCEDO_MAIN_FONT_SRC}" "$<TARGET_BUNDLE_CONTENT_DIR:alcedo_main>/MacOS/fonts/main_Inter.ttf"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${ALCEDO_MAIN_ZH_FONT_SRC}" "$<TARGET_BUNDLE_CONTENT_DIR:alcedo_main>/MacOS/fonts/main_NotoSans_zh.ttf"
        VERBATIM
    )
else()
    add_custom_command(TARGET alcedo_main POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:alcedo_main>/fonts"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${ALCEDO_MAIN_FONT_SRC}" "$<TARGET_FILE_DIR:alcedo_main>/fonts/main_Inter.ttf"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${ALCEDO_MAIN_ZH_FONT_SRC}" "$<TARGET_FILE_DIR:alcedo_main>/fonts/main_NotoSans_zh.ttf"
        VERBATIM
    )
endif()

# Ship DemosaicNet weights next to the executable for build-tree and installed
# bundles. Runtime resolves config/models/{bayer,xtrans}.safetensors relative
# to the executable (the model cache of VulkanDemosaicNet).
set(_alcedo_demosaicnet_model_src_dir "${ALCEDO_SRC_ROOT}/config/models")
set(_alcedo_demosaicnet_model_files
    "${_alcedo_demosaicnet_model_src_dir}/bayer.safetensors"
    "${_alcedo_demosaicnet_model_src_dir}/xtrans.safetensors"
)
if(APPLE AND ALCEDO_MACOS_BUNDLE)
    set(_alcedo_demosaicnet_model_dest_dir
        "$<TARGET_BUNDLE_CONTENT_DIR:alcedo_main>/MacOS/config/models")
else()
    set(_alcedo_demosaicnet_model_dest_dir "$<TARGET_FILE_DIR:alcedo_main>/config/models")
endif()
add_custom_command(TARGET alcedo_main POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "${_alcedo_demosaicnet_model_dest_dir}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${_alcedo_demosaicnet_model_files}
        "${_alcedo_demosaicnet_model_dest_dir}"
    COMMAND_EXPAND_LISTS
    VERBATIM
)

# The film print reads its resources from config/film_print next to the executable. They are not in
# Git, so a build with no resource directory stops a film print render with the error that names
# the file.
if(ALCEDO_FILM_PRINT_RESOURCE_DIR)
    add_custom_command(TARGET alcedo_main POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
            "${ALCEDO_FILM_PRINT_RESOURCE_DIR}"
            "$<TARGET_FILE_DIR:alcedo_main>/config/film_print"
        VERBATIM
    )
endif()

if(WIN32 AND TARGET puerhlab_lensfun)
    add_custom_command(TARGET alcedo_main POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:puerhlab_lensfun>"
            "$<TARGET_FILE_DIR:alcedo_main>/lensfun.dll"
        VERBATIM
    )
endif()

if(TARGET alcedo_main AND ALCEDO_DUCKDB_VSS_EXTENSION AND ALCEDO_DUCKDB_FTS_EXTENSION)
    if(APPLE AND ALCEDO_MACOS_BUNDLE)
        set(_alcedo_duckdb_extension_runtime_dir
            "$<TARGET_BUNDLE_CONTENT_DIR:alcedo_main>/Resources/duckdb_extensions")
    else()
        set(_alcedo_duckdb_extension_runtime_dir "$<TARGET_FILE_DIR:alcedo_main>/duckdb_extensions")
    endif()
    add_custom_command(TARGET alcedo_main POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E remove_directory "$<TARGET_FILE_DIR:alcedo_main>/duckdb_extensions"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${_alcedo_duckdb_extension_runtime_dir}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${ALCEDO_DUCKDB_VSS_EXTENSION}"
            "${_alcedo_duckdb_extension_runtime_dir}/vss.duckdb_extension"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${ALCEDO_DUCKDB_FTS_EXTENSION}"
            "${_alcedo_duckdb_extension_runtime_dir}/fts.duckdb_extension"
        VERBATIM
    )
endif()

if(ALCEDO_BUILD_SEMANTIC_SIDECAR AND TARGET alcedo_mind_sidecar)
    add_custom_target(alcedo_mind_sidecar_runtime_copy ALL
        COMMAND ${CMAKE_COMMAND}
            "-DALCEDO_MIND_BINARY=${ALCEDO_MIND_BINARY}"
            "-DALCEDO_MIND_TARGET_DIR=${ALCEDO_MIND_TARGET_DIR}"
            "-DALCEDO_MIND_DEST_DIR=$<TARGET_FILE_DIR:alcedo_main>"
            -P "${CMAKE_SOURCE_DIR}/scripts/cmake/copy_semantic_sidecar.cmake"
        DEPENDS alcedo_mind_sidecar
        COMMENT "Copying semantic runtime sidecar next to alcedo_main"
        VERBATIM
    )
    add_dependencies(alcedo_main alcedo_mind_sidecar_runtime_copy)
endif()

# ONNX Runtime DirectML of AI Denoise (decoders/CMakeLists.txt). The copy fails when the
# DirectML.dll of the AI Mask sidecar differs from the DirectML.dll of the package.
if(COMMAND alcedo_copy_onnxruntime_directml_runtime AND TARGET alcedo_main)
    alcedo_copy_onnxruntime_directml_runtime(alcedo_main)
endif()

# The Vulkan start check (#1302) runs alcedo-gpu-check from the folder of the application
# executable. On Windows the program is built into that folder (ALCEDO_BINARY_ROOT). Elsewhere
# alcedo_main is built into this folder or into its bundle, so the build tree gets a copy there, as
# the installed bundle does; without it each start on Vulkan, the headless host of the automation
# tests included, reports the check program missing. src/tools makes alcedo_main depend on
# alcedo_gpu_check, so the program is built first.
if(NOT WIN32 AND ALCEDO_VULKAN_ENABLED AND TARGET alcedo_main)
    if(APPLE AND ALCEDO_MACOS_BUNDLE)
        set(_gpu_check_dest_dir "$<TARGET_BUNDLE_CONTENT_DIR:alcedo_main>/MacOS")
    else()
        set(_gpu_check_dest_dir "$<TARGET_FILE_DIR:alcedo_main>")
    endif()
    add_custom_command(TARGET alcedo_main POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${_gpu_check_dest_dir}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:alcedo_gpu_check>"
            "${_gpu_check_dest_dir}/"
        VERBATIM
    )
    unset(_gpu_check_dest_dir)
endif()

# aria2c is bundled next to alcedo_main for accelerated model downloads.
include("${CMAKE_SOURCE_DIR}/scripts/cmake/fetch_aria2.cmake")
if(ALCEDO_ARIA2C_BINARY AND TARGET alcedo_main)
    if(APPLE AND ALCEDO_MACOS_BUNDLE)
        set(_aria2c_dest_dir "$<TARGET_BUNDLE_CONTENT_DIR:alcedo_main>/MacOS")
    else()
        set(_aria2c_dest_dir "$<TARGET_FILE_DIR:alcedo_main>")
    endif()
    add_custom_command(TARGET alcedo_main POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${_aria2c_dest_dir}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${ALCEDO_ARIA2C_BINARY}" "${_aria2c_dest_dir}"
        VERBATIM
    )
    if(NOT WIN32)
        add_custom_command(TARGET alcedo_main POST_BUILD
            COMMAND chmod +x "${_aria2c_dest_dir}/aria2c"
            VERBATIM
        )
    endif()
endif()

if(APPLE AND ALCEDO_MACOS_BUNDLE)
    # Incremental builds do not clear files that an older target definition copied, and
    # `cmake --install` copies the whole build-tree bundle. Remove the retired icon resources
    # (bird, OR, AO) so the bundle holds only the icons that Info.plist names. Runs before the
    # signing command below, which seals the bundle.
    add_custom_command(TARGET alcedo_main POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E rm -f
            "$<TARGET_BUNDLE_CONTENT_DIR:alcedo_main>/Resources/alcedo_icon.icns"
            "$<TARGET_BUNDLE_CONTENT_DIR:alcedo_main>/Resources/alcedo_studio_or.icns"
            "$<TARGET_BUNDLE_CONTENT_DIR:alcedo_main>/Resources/alcedo_studio_ao.icns"
        COMMENT "Removing retired app icon resources from the macOS bundle"
        VERBATIM
    )
endif()

# The linker signs the executable before the bundle resources above are copied.
# Re-sign the complete build-tree bundle last so Launch Services and Dock see a
# valid application identity during direct development launches as well as from
# installed/package builds.
if(APPLE AND ALCEDO_MACOS_BUNDLE AND
   NOT "${ALCEDO_MACOS_CODESIGN_IDENTITY}" STREQUAL "")
    find_program(ALCEDO_CODESIGN_EXECUTABLE codesign REQUIRED)
    if(ALCEDO_MACOS_CODESIGN_TIMESTAMP)
        set(_alcedo_build_codesign_timestamp --timestamp)
    else()
        set(_alcedo_build_codesign_timestamp --timestamp=none)
    endif()
    add_custom_command(TARGET alcedo_main POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E touch "$<TARGET_BUNDLE_DIR:alcedo_main>"
        COMMAND "${ALCEDO_CODESIGN_EXECUTABLE}"
            --force
            --deep
            ${ALCEDO_MACOS_CODESIGN_OPTIONS}
            --sign "${ALCEDO_MACOS_CODESIGN_IDENTITY}"
            ${_alcedo_build_codesign_timestamp}
            "$<TARGET_BUNDLE_DIR:alcedo_main>"
        COMMENT "Signing complete macOS build-tree app bundle"
        COMMAND_EXPAND_LISTS
        VERBATIM
    )
endif()

add_test(NAME ProductionBinaryLoadsQuickQanavaModule
    COMMAND alcedo_main --verify-qml-imports
)
set_tests_properties(ProductionBinaryLoadsQuickQanavaModule PROPERTIES
    PASS_REGULAR_EXPRESSION "qml.imports.ok=QuickQanava"
    FAIL_REGULAR_EXPRESSION "module .*QuickQanava"
    WORKING_DIRECTORY "$<TARGET_FILE_DIR:alcedo_main>"
    LABELS "quickqanava;package"
    TIMEOUT 60
)

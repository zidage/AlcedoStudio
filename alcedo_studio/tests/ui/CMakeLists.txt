# Windows lensfun/duckdb runtime fixup for every EXECUTABLE in this directory.
include("${ALCEDO_TEST_ROOT}/cmake/AlcedoTestRegistration.cmake")

# Headless QApplication tests set QT_QPA_PLATFORM=offscreen. Isolated
# *_runtime/ dirs only contain applocal DLLs, so QLibraryInfo resolves plugins to
# <exe>/plugins (empty). Stamp the real Qt platforms path into every target in
# this directory and deploy qoffscreen into each runtime as a fallback.
get_filename_component(ALCEDO_QT_PLATFORMS_DIR
  "${Qt6_DIR}/../../../plugins/platforms" ABSOLUTE)
get_filename_component(ALCEDO_QT_QML_IMPORT_DIR
  "${Qt6_DIR}/../../../qml" ABSOLUTE)
if(NOT EXISTS "${ALCEDO_QT_PLATFORMS_DIR}")
  message(WARNING
    "alcedo ui tests: Qt platforms dir missing at ${ALCEDO_QT_PLATFORMS_DIR}; "
    "WorkspaceShellTest and other offscreen QPA suites will exit 3 at startup.")
endif()
add_compile_definitions(
  ALCEDO_QT_PLUGIN_PATH="${ALCEDO_QT_PLATFORMS_DIR}"
  ALCEDO_QT_QML_IMPORT_PATH="${ALCEDO_QT_QML_IMPORT_DIR}"
)

# Production Main.qml now parses EditorNodesPanel, which imports QuickQanava.
# Executables that load that tree must link the static plugin. Callers still
# initialize after addImportPath("qrc:/").
function(alcedo_link_quickqanava_qml target)
  target_link_libraries(${target} PRIVATE QuickQanava QuickQanavaplugin)
endfunction()

function(alcedo_deploy_qt_offscreen_platform_plugin target_name)
  if(NOT WIN32 OR NOT TARGET ${target_name})
    return()
  endif()
  get_target_property(_done ${target_name} ALCEDO_QT_OFFSCREEN_PLUGIN_DEPLOYED)
  if(_done)
    return()
  endif()
  set_target_properties(${target_name} PROPERTIES ALCEDO_QT_OFFSCREEN_PLUGIN_DEPLOYED TRUE)

  set(_debug_plugin "${ALCEDO_QT_PLATFORMS_DIR}/qoffscreend.dll")
  set(_release_plugin "${ALCEDO_QT_PLATFORMS_DIR}/qoffscreen.dll")
  if(NOT EXISTS "${_debug_plugin}" AND NOT EXISTS "${_release_plugin}")
    return()
  endif()

  add_custom_command(TARGET ${target_name} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory
            "$<TARGET_FILE_DIR:${target_name}>/plugins/platforms"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<IF:$<CONFIG:Debug>,${_debug_plugin},${_release_plugin}>"
            "$<TARGET_FILE_DIR:${target_name}>/plugins/platforms/"
    COMMENT "Alcedo: deploy Qt offscreen platform plugin for ${target_name}"
    VERBATIM)
endfunction()

function(alcedo_finalize_current_ui_test_qt_offscreen_plugins)
  get_property(_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
  foreach(_t IN LISTS _targets)
    if(TARGET "${_t}")
      get_target_property(_type "${_t}" TYPE)
      if(_type STREQUAL "EXECUTABLE")
        alcedo_deploy_qt_offscreen_platform_plugin("${_t}")
      endif()
    endif()
  endforeach()
endfunction()

cmake_language(DEFER CALL alcedo_finalize_current_ui_test_qt_offscreen_plugins)

# Prefer PRE_TEST discovery for every UI gtest target. POST_BUILD discovery runs
# each EXE at generate/test-list time; a single stale offscreen-plugin binary
# (exit 3 / hang) blocks `ctest -N` for the whole ui/ tree.
set(CMAKE_GTEST_DISCOVER_TESTS_DISCOVERY_MODE PRE_TEST)

function(alcedo_ui_gtest_discover_tests target_name)
  gtest_discover_tests(${target_name} ${ARGN}
    DISCOVERY_MODE PRE_TEST
    DISCOVERY_TIMEOUT 120)
endfunction()

# The display color of the editor windows on macOS: Qt Quick on Metal for the Vulkan editor too.
if(APPLE)
  add_executable(EditorWindowColorManagementTest
      ${ALCEDO_TEST_ROOT}/ui/editor_window_color_management_test.mm)
  target_include_directories(EditorWindowColorManagementTest PUBLIC ${ALCEDO_INCLUDE_DIR})
  target_link_libraries(EditorWindowColorManagementTest
      PRIVATE EditorRhiViewport ExportIccProfileResolver GTest::gtest_main)
  set_source_files_properties(
      ${ALCEDO_TEST_ROOT}/ui/editor_window_color_management_test.mm
      PROPERTIES LANGUAGE OBJCXX)
  alcedo_ui_gtest_discover_tests(EditorWindowColorManagementTest
      TEST_PREFIX "EditorWindowColorManagementTest."
      PROPERTIES LABELS "editor_rhi;metal;display_output")
  alcedo_register_test_target(EditorWindowColorManagementTest ui)
endif()

# Macro to reduce boilerplate for UI test targets.
macro(def_ui_test TARGET_NAME SOURCE_FILE)
    add_executable(${TARGET_NAME}
        ${ALCEDO_TEST_ROOT}/ui/${SOURCE_FILE}
    )
    target_include_directories(${TARGET_NAME}
        PUBLIC ${ALCEDO_INCLUDE_DIR}
        PRIVATE ${ALCEDO_TEST_DIR}
    )
    target_link_libraries(${TARGET_NAME}
        PRIVATE
            AlcedoInProcessTestMain
            AlbumBackendLib
            StorageInvariantsTestSupport
            GTest::gtest
            Qt6::Test
            Qt6::Core
    )
    include(GoogleTest)
    if(NOT "${ARGN}" STREQUAL "")
        alcedo_ui_gtest_discover_tests(${TARGET_NAME} TEST_PREFIX "${TARGET_NAME}."
            PROPERTIES LABELS ${ARGN})
    else()
        alcedo_ui_gtest_discover_tests(${TARGET_NAME} TEST_PREFIX "${TARGET_NAME}.")
    endif()
endmacro()

# Phase 0: production Main.qml host suppression, recursive camera-tree import,
# and the GUI-thread JSON Lines probe used by later automation phases.
add_executable(UiFuzzAutomationTest
    ${ALCEDO_TEST_ROOT}/ui/ui_fuzz_automation_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
    ${ALCEDO_SRC_DIR}/ui/alcedo_main/application_module_qml_types.cpp
    ${ALCEDO_SRC_DIR}/include/ui/alcedo_main/application_module_qml_types.hpp
    ${ALCEDO_SRC_DIR}/ui/alcedo_studio_test_host/probe_json.cpp
    ${ALCEDO_SRC_DIR}/ui/alcedo_studio_test_host/probe_json.hpp
    ${ALCEDO_SRC_DIR}/ui/alcedo_studio_test_host/probe_item_tree.cpp
    ${ALCEDO_SRC_DIR}/ui/alcedo_studio_test_host/probe_item_tree.hpp
    ${ALCEDO_SRC_DIR}/ui/alcedo_studio_test_host/probe_input_injector.cpp
    ${ALCEDO_SRC_DIR}/ui/alcedo_studio_test_host/probe_input_injector.hpp
    ${ALCEDO_SRC_DIR}/ui/alcedo_studio_test_host/probe_property_wait.cpp
    ${ALCEDO_SRC_DIR}/ui/alcedo_studio_test_host/probe_property_wait.hpp
    ${ALCEDO_SRC_DIR}/ui/alcedo_studio_test_host/test_probe.cpp
    ${ALCEDO_SRC_DIR}/ui/alcedo_studio_test_host/test_probe.hpp
)
target_include_directories(UiFuzzAutomationTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR} ${ALCEDO_SRC_DIR}/ui/alcedo_studio_test_host
)
target_link_libraries(UiFuzzAutomationTest
    PRIVATE
        AlbumBackendLib
        AlcedoMainQml
        AlcedoMainQmlplugin
        GTest::gtest
        Qt6::Core
        Qt6::Gui
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickDialogs2
        Qt6::QuickEffects
        Qt6::Network
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(UiFuzzAutomationTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
if(COMMAND qt_finalize_target)
    qt_finalize_target(UiFuzzAutomationTest)
elseif(COMMAND qt_finalize_executable)
    qt_finalize_executable(UiFuzzAutomationTest)
endif()
if(COMMAND qt_import_qml_plugins)
    qt_import_qml_plugins(UiFuzzAutomationTest)
endif()
alcedo_ui_gtest_discover_tests(UiFuzzAutomationTest
    TEST_PREFIX "UiFuzzAutomationTest."
    PROPERTIES LABELS "automation;phase0;phase1" TIMEOUT 1800
)
alcedo_register_test_target(UiFuzzAutomationTest ui)


# Editor session history owns Mini-Git working state and immutable captures.
# Link the production adapters directly (not AlbumBackendLib) so the binary does
# not pull the full QML/Qt shell graph into a unit-test process.
# Production sources of the editor history port, shared by the binaries that drive it directly.
set(ALCEDO_EDITOR_HISTORY_PORT_SOURCES
    ${CMAKE_SOURCE_DIR}/alcedo_studio/src/ui/alcedo_main/album_backend/editor_session_history_port.cpp
    ${CMAKE_SOURCE_DIR}/alcedo_studio/src/ui/alcedo_main/album_backend/editor_history_state_detail.cpp
    ${CMAKE_SOURCE_DIR}/alcedo_studio/src/ui/alcedo_main/album_backend/editor_history_shared_helpers.cpp
    ${CMAKE_SOURCE_DIR}/alcedo_studio/src/ui/alcedo_main/album_backend/editor_history_projection.cpp
    ${CMAKE_SOURCE_DIR}/alcedo_studio/src/ui/alcedo_main/album_backend/editor_history_mutation.cpp
    ${CMAKE_SOURCE_DIR}/alcedo_studio/src/ui/alcedo_main/album_backend/editor_history_version_refs.cpp
    ${CMAKE_SOURCE_DIR}/alcedo_studio/src/ui/alcedo_main/album_backend/editor_history_transfer.cpp
    ${CMAKE_SOURCE_DIR}/alcedo_studio/src/ui/alcedo_main/album_backend/editor_history_checkpoint.cpp
    ${CMAKE_SOURCE_DIR}/alcedo_studio/src/ui/alcedo_main/album_backend/editor_history_commit_presentation.cpp
    ${CMAKE_SOURCE_DIR}/alcedo_studio/src/ui/alcedo_main/album_backend/editor_session_pipeline_port.cpp)
add_executable(EditorSessionHistoryPortTest
    ${ALCEDO_TEST_ROOT}/edit/history/editor_session_history_port_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/history/editor_document_history_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/history/editor_profile_tone_entry_history_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/history/editor_version_checkout_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/history/editor_node_topology_history_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/history/editor_document_paste_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/history/editor_committed_snapshot_publication_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/history/editor_working_document_test.cpp
    ${ALCEDO_EDITOR_HISTORY_PORT_SOURCES})
target_include_directories(EditorSessionHistoryPortTest
  PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR} ${ALCEDO_TEST_ROOT}/edit/graph)
target_link_libraries(EditorSessionHistoryPortTest
  ProfileToneCurve
  AdjustmentTransferService
  AiMaskAnalysisImage
  BrowserPreviewImage
  EditorComparisonInputs
  EditorWorkingDocument
  EditorSessionEditController
  EditorNodeGraphDraft
  EditorNodeGraphProjection
  EditorAdjustmentPipeline
  EditorPipelineCommandService
  EditorPanelProjection
  PipelineHistoryApplier
  EditGraph
  EditMaskCore
  EditorMiniGitMaterializer
  PipelineMgmtService
  ProjectService
  PipelineHistory
  EditPipeline
  EditRuntime
  GTest::gtest_main)
# Land next to the shared tests runtime DLLs (not the heavier ui/ shell DLL set).
set_target_properties(EditorSessionHistoryPortTest PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/alcedo_studio/tests"
  RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/alcedo_studio/tests"
  RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/alcedo_studio/tests")
alcedo_ui_gtest_discover_tests(EditorSessionHistoryPortTest
  TEST_PREFIX "EditorSessionHistoryPortTest."
  PROPERTIES LABELS "editor_history;editor_session;ci_core_flow")
# Lands in the shared tests/ dir; still overwrite vcpkg applocal lensfun there.
alcedo_register_test_target(EditorSessionHistoryPortTest ui)

# Editor comparison inputs read the held history through the real history port; same direct
# adapter link rule as EditorSessionHistoryPortTest.
add_executable(EditorComparisonInputsTest
    ${ALCEDO_TEST_ROOT}/app/editor_comparison_inputs_test.cpp
    ${ALCEDO_TEST_ROOT}/app/ai_mask_analysis_image_test.cpp
    ${ALCEDO_EDITOR_HISTORY_PORT_SOURCES})
target_include_directories(EditorComparisonInputsTest
  PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR} ${ALCEDO_TEST_ROOT}/edit/graph)
target_link_libraries(EditorComparisonInputsTest
  AiMaskAnalysisImage
  BrowserPreviewImage
  EditorComparisonInputs
  AdjustmentTransferService
  EditorWorkingDocument
  EditorSessionEditController
  EditorNodeGraphDraft
  EditorNodeGraphProjection
  EditorAdjustmentPipeline
  EditorPipelineCommandService
  EditorPanelProjection
  PipelineHistoryApplier
  EditGraph
  EditMaskCore
  EditorMiniGitMaterializer
  PipelineMgmtService
  ProjectService
  PipelineHistory
  EditPipeline
  GTest::gtest_main)
set_target_properties(EditorComparisonInputsTest PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/alcedo_studio/tests"
  RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/alcedo_studio/tests"
  RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/alcedo_studio/tests")
alcedo_ui_gtest_discover_tests(EditorComparisonInputsTest
  TEST_PREFIX "EditorComparisonInputsTest."
  PROPERTIES LABELS "editor_history;editor_session;editor_comparison")
alcedo_register_test_target(EditorComparisonInputsTest ui)

# The editor comparison through the production session facade over the real history port: entry
# admission, action restriction, captured working values, Version sources, close, and image switch.
# Also the AI Mask edit Open, Commit, and Cancel over the same ports (SM5.3).
add_executable(EditorComparisonServiceTest
    ${ALCEDO_TEST_ROOT}/app/editor_comparison_service_test.cpp
    ${ALCEDO_TEST_ROOT}/app/editor_ai_mask_edit_service_test.cpp
    ${ALCEDO_EDITOR_HISTORY_PORT_SOURCES})
target_include_directories(EditorComparisonServiceTest
  PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR} ${ALCEDO_TEST_ROOT}/edit/graph)
target_link_libraries(EditorComparisonServiceTest
  EditorSessionService
  EditorComparisonService
  AiMaskAnalysisImage
  BrowserPreviewImage
  EditorComparisonInputs
  AdjustmentTransferService
  EditorWorkingDocument
  EditorSessionEditController
  EditorNodeGraphDraft
  EditorNodeGraphProjection
  EditorAdjustmentPipeline
  EditorPipelineCommandService
  EditorPanelProjection
  PipelineHistoryApplier
  EditGraph
  EditMaskCore
  EditorMiniGitMaterializer
  PipelineMgmtService
  ProjectService
  PipelineHistory
  EditPipeline
  GTest::gtest_main)
set_target_properties(EditorComparisonServiceTest PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/alcedo_studio/tests"
  RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/alcedo_studio/tests"
  RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/alcedo_studio/tests")
alcedo_ui_gtest_discover_tests(EditorComparisonServiceTest
  TEST_PREFIX "EditorComparisonServiceTest."
  PROPERTIES LABELS "editor_session;editor_comparison")
alcedo_register_test_target(EditorComparisonServiceTest ui)

# The AI Mask coverage preview through the production session facade over the real history port
# (SM8.7): a real AiMaskEditSession over a fake runner and a recording coverage port.
add_executable(EditorMaskCoveragePreviewTest
    ${ALCEDO_TEST_ROOT}/app/editor_mask_coverage_preview_test.cpp
    ${ALCEDO_TEST_ROOT}/app/editor_mask_range_coverage_test.cpp
    ${ALCEDO_TEST_ROOT}/app/editor_curve_input_histogram_test.cpp
    ${ALCEDO_TEST_ROOT}/app/editor_pipeline_point_sample_test.cpp
    ${ALCEDO_EDITOR_HISTORY_PORT_SOURCES})
target_include_directories(EditorMaskCoveragePreviewTest
  PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR} ${ALCEDO_TEST_ROOT}/edit/graph)
target_link_libraries(EditorMaskCoveragePreviewTest
  EditorSessionService
  EditorMaskCoveragePreview
  AiMaskEditSession
  EditorComparisonService
  AiMaskAnalysisImage
  BrowserPreviewImage
  EditorComparisonInputs
  AdjustmentTransferService
  EditorWorkingDocument
  EditorSessionEditController
  EditorNodeGraphDraft
  EditorNodeGraphProjection
  EditorAdjustmentPipeline
  EditorPipelineCommandService
  EditorPanelProjection
  PipelineHistoryApplier
  EditGraph
  EditMaskCore
  EditorMiniGitMaterializer
  PipelineMgmtService
  ProjectService
  PipelineHistory
  EditPipeline
  GTest::gtest_main)
set_target_properties(EditorMaskCoveragePreviewTest PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/alcedo_studio/tests"
  RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/alcedo_studio/tests"
  RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/alcedo_studio/tests")
alcedo_ui_gtest_discover_tests(EditorMaskCoveragePreviewTest
  TEST_PREFIX "EditorMaskCoveragePreviewTest."
  PROPERTIES LABELS "editor_session;ai_mask")
alcedo_register_test_target(EditorMaskCoveragePreviewTest ui)

# Undo, Redo, head moves, and Paste refused while a slider input sequence or a Mask edit is open,
# through the production session facade over the real history port.
add_executable(EditorHistoryMoveDuringInputTest
    ${ALCEDO_TEST_ROOT}/app/editor_history_move_during_input_test.cpp
    ${ALCEDO_EDITOR_HISTORY_PORT_SOURCES})
target_include_directories(EditorHistoryMoveDuringInputTest
  PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR} ${ALCEDO_TEST_ROOT}/edit/graph)
target_link_libraries(EditorHistoryMoveDuringInputTest
  EditorSessionService
  EditorComparisonService
  AiMaskAnalysisImage
  BrowserPreviewImage
  EditorComparisonInputs
  AdjustmentTransferService
  EditorWorkingDocument
  EditorSessionEditController
  EditorNodeGraphDraft
  EditorNodeGraphProjection
  EditorAdjustmentPipeline
  EditorPipelineCommandService
  EditorPanelProjection
  PipelineHistoryApplier
  EditGraph
  EditMaskCore
  EditorMiniGitMaterializer
  PipelineMgmtService
  ProjectService
  PipelineHistory
  EditPipeline
  GTest::gtest_main)
set_target_properties(EditorHistoryMoveDuringInputTest PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/alcedo_studio/tests"
  RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/alcedo_studio/tests"
  RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/alcedo_studio/tests")
alcedo_ui_gtest_discover_tests(EditorHistoryMoveDuringInputTest
  TEST_PREFIX "EditorHistoryMoveDuringInputTest."
  PROPERTIES LABELS "editor_history;editor_session;ci_core_flow")
alcedo_register_test_target(EditorHistoryMoveDuringInputTest ui)

# AI Denoise integration plan, DN7: the model error of the open photo and the switch through the
# production session facade over the real history port.
add_executable(EditorAiDenoiseSessionTest
    ${ALCEDO_TEST_ROOT}/app/editor_ai_denoise_session_test.cpp
    ${ALCEDO_EDITOR_HISTORY_PORT_SOURCES})
target_include_directories(EditorAiDenoiseSessionTest
  PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR} ${ALCEDO_TEST_ROOT}/edit/graph)
target_link_libraries(EditorAiDenoiseSessionTest
  EditorSessionService
  EditorComparisonService
  AiMaskAnalysisImage
  BrowserPreviewImage
  EditorComparisonInputs
  AdjustmentTransferService
  EditorWorkingDocument
  EditorSessionEditController
  EditorNodeGraphDraft
  EditorNodeGraphProjection
  EditorAdjustmentPipeline
  EditorPipelineCommandService
  EditorPanelProjection
  PipelineHistoryApplier
  EditGraph
  EditMaskCore
  EditorMiniGitMaterializer
  PipelineMgmtService
  ProjectService
  PipelineHistory
  EditPipeline
  GTest::gtest_main)
set_target_properties(EditorAiDenoiseSessionTest PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/alcedo_studio/tests"
  RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/alcedo_studio/tests"
  RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/alcedo_studio/tests")
alcedo_ui_gtest_discover_tests(EditorAiDenoiseSessionTest
  TEST_PREFIX "EditorAiDenoiseSessionTest."
  PROPERTIES LABELS "editor_session")
alcedo_register_test_target(EditorAiDenoiseSessionTest ui)

# Checkpoint storage owns Mini-Git materialization and recovery.
# Same direct-adapter link rule as history port: avoid AlbumBackendLib for unit runs.
add_executable(EditorSessionCheckpointStoreTest
    ${ALCEDO_TEST_ROOT}/edit/history/editor_session_checkpoint_store_test.cpp
    ${CMAKE_SOURCE_DIR}/alcedo_studio/src/ui/alcedo_main/album_backend/editor_session_checkpoint_store.cpp)
target_include_directories(EditorSessionCheckpointStoreTest
  PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(EditorSessionCheckpointStoreTest
  EditorMiniGitMaterializer
  EditorSaveCheckpointCoordinator
  ProjectService
  PipelineHistory
  Storage
  GTest::gtest_main)
set_target_properties(EditorSessionCheckpointStoreTest PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/alcedo_studio/tests"
  RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/alcedo_studio/tests"
  RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/alcedo_studio/tests")
alcedo_ui_gtest_discover_tests(EditorSessionCheckpointStoreTest
  TEST_PREFIX "EditorSessionCheckpointStoreTest."
  PROPERTIES LABELS "editor_history;editor_session;ci_core_flow")
alcedo_register_test_target(EditorSessionCheckpointStoreTest ui)

# Phase 6C-5: thumbnail invalidation port unit tests (no project/database needed).
add_executable(EditorSessionThumbnailPortTest
    ${ALCEDO_TEST_ROOT}/ui/editor_session_thumbnail_port_test.cpp)
target_include_directories(EditorSessionThumbnailPortTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(EditorSessionThumbnailPortTest
  AlbumBackendLib
  GTest::gtest_main)
alcedo_ui_gtest_discover_tests(EditorSessionThumbnailPortTest
  TEST_PREFIX "EditorSessionThumbnailPortTest."
  PROPERTIES LABELS "editor_session")
alcedo_register_test_target(EditorSessionThumbnailPortTest ui)

# Pipeline guard and task publication ports own their state independently.
add_executable(EditorSessionPipelinePortTest
    ${ALCEDO_TEST_ROOT}/ui/editor_session_pipeline_port_test.cpp)
target_include_directories(EditorSessionPipelinePortTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(EditorSessionPipelinePortTest
  AlbumBackendLib
  PipelineHistory
  GTest::gtest_main)
alcedo_ui_gtest_discover_tests(EditorSessionPipelinePortTest
  TEST_PREFIX "EditorSessionPipelinePortTest."
  PROPERTIES LABELS "editor_session")
alcedo_register_test_target(EditorSessionPipelinePortTest ui)

add_executable(EditorSessionTaskPortTest
    ${ALCEDO_TEST_ROOT}/ui/editor_session_task_port_test.cpp)
target_include_directories(EditorSessionTaskPortTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(EditorSessionTaskPortTest
  AlbumBackendLib
  GTest::gtest_main)
alcedo_ui_gtest_discover_tests(EditorSessionTaskPortTest
  TEST_PREFIX "EditorSessionTaskPortTest."
  PROPERTIES LABELS "editor_session")
alcedo_register_test_target(EditorSessionTaskPortTest ui)

add_executable(EditorSessionRenderSchedulerPortTest
    ${ALCEDO_TEST_ROOT}/ui/editor_session_render_scheduler_port_test.cpp)
target_include_directories(EditorSessionRenderSchedulerPortTest PUBLIC ${ALCEDO_INCLUDE_DIR})
# The GPU fixture reads the sample DNG profile through LibRaw itself. The project LibRaw headers
# must come before the vcpkg include directory, which also has a libraw/libraw.h.
if(TARGET puerhlab_libraw)
  target_include_directories(EditorSessionRenderSchedulerPortTest BEFORE PRIVATE
    $<TARGET_PROPERTY:puerhlab_libraw,INTERFACE_INCLUDE_DIRECTORIES>)
endif()
target_link_libraries(EditorSessionRenderSchedulerPortTest
  AlbumBackendLib
  libraw::raw_r
  GTest::gtest_main)
alcedo_ui_gtest_discover_tests(EditorSessionRenderSchedulerPortTest
  TEST_PREFIX "EditorSessionRenderSchedulerPortTest."
  PROPERTIES LABELS "editor_session")
alcedo_register_test_target(EditorSessionRenderSchedulerPortTest ui)

add_executable(PresentationRegistryTest
    ${ALCEDO_TEST_ROOT}/ui/presentation_registry_test.cpp)
target_include_directories(PresentationRegistryTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(PresentationRegistryTest
  AlbumBackendLib
  GTest::gtest_main)
alcedo_ui_gtest_discover_tests(PresentationRegistryTest
  TEST_PREFIX "PresentationRegistryTest."
  PROPERTIES LABELS "editor_session")
alcedo_register_test_target(PresentationRegistryTest ui)


# Comparison frames of a 45 MP RAW through the render port on Vulkan (#1326 step 3): both sides
# present to their photo slot targets; timing and device memory evidence.
add_executable(EditorComparisonPairFrameTest
    ${ALCEDO_TEST_ROOT}/ui/editor_comparison_pair_frame_test.cpp)
target_include_directories(EditorComparisonPairFrameTest PUBLIC ${ALCEDO_INCLUDE_DIR})
if(TARGET puerhlab_libraw)
  target_include_directories(EditorComparisonPairFrameTest BEFORE PRIVATE
    $<TARGET_PROPERTY:puerhlab_libraw,INTERFACE_INCLUDE_DIRECTORIES>)
endif()
target_link_libraries(EditorComparisonPairFrameTest
  AlbumBackendLib
  AutomationHostLib
  libraw::raw_r
  GTest::gtest_main)
alcedo_ui_gtest_discover_tests(EditorComparisonPairFrameTest
  TEST_PREFIX "EditorComparisonPairFrameTest."
  PROPERTIES LABELS "editor_session;editor_comparison")
alcedo_register_test_target(EditorComparisonPairFrameTest ui)

# The fixture of the path from a slider drag to the frame on a display target (#1489): the
# production editor without a window, on a CI RAW file, with recording displays. Tests that
# measure or check that path link this library.
add_library(EditorSliderToDisplayTestSupport STATIC EXCLUDE_FROM_ALL
    ${ALCEDO_TEST_SUPPORT_ROOT}/editor_slider_to_display_fixture.cpp)
target_include_directories(EditorSliderToDisplayTestSupport
    PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(EditorSliderToDisplayTestSupport
    PUBLIC AlbumBackendLib AutomationHostLib GTest::gtest Qt6::Core Qt6::Test)

add_executable(EditorSliderToDisplayFixtureTest
    ${ALCEDO_TEST_ROOT}/ui/editor_slider_to_display_fixture_test.cpp)
target_link_libraries(EditorSliderToDisplayFixtureTest
    PRIVATE AlcedoInProcessTestMain EditorSliderToDisplayTestSupport)
alcedo_ui_gtest_discover_tests(EditorSliderToDisplayFixtureTest
  TEST_PREFIX "EditorSliderToDisplayFixtureTest."
  PROPERTIES LABELS "editor_session;editor_render")
alcedo_register_test_target(EditorSliderToDisplayFixtureTest ui)

add_executable(EditorDetailRegionDisplayTest
    ${ALCEDO_TEST_ROOT}/ui/editor_detail_region_display_test.cpp)
target_link_libraries(EditorDetailRegionDisplayTest
    PRIVATE AlcedoInProcessTestMain EditorSliderToDisplayTestSupport)
alcedo_ui_gtest_discover_tests(EditorDetailRegionDisplayTest
  TEST_PREFIX "EditorDetailRegionDisplayTest."
  PROPERTIES LABELS "editor_session;editor_render")
alcedo_register_test_target(EditorDetailRegionDisplayTest ui)

# Detail page (#1490): the region owner of the card on the production editor path.
add_executable(EditorDetailInspectorTest
    ${ALCEDO_TEST_ROOT}/ui/editor_detail_inspector_test.cpp)
target_link_libraries(EditorDetailInspectorTest
    PRIVATE AlcedoInProcessTestMain EditorSliderToDisplayTestSupport)
alcedo_ui_gtest_discover_tests(EditorDetailInspectorTest
  TEST_PREFIX "EditorDetailInspectorTest."
  PROPERTIES LABELS "editor_session;editor_render")
alcedo_register_test_target(EditorDetailInspectorTest ui)

# AI Denoise integration plan, DN7: the switch owner of the editor.
def_ui_test(EditorAiDenoiseControlTest editor_ai_denoise_control_test.cpp)
alcedo_register_test_target(EditorAiDenoiseControlTest ui)
# AI Denoise integration plan, DN8: Turn Off AI Denoise of an export queue item.
def_ui_test(ExportAiDenoiseControlTest export_ai_denoise_control_test.cpp)
alcedo_register_test_target(ExportAiDenoiseControlTest ui)

# AI Denoise integration plan, DN14: the image of the editor viewport before the first frame.
def_ui_test(EditorViewportPlaceholderTest editor_viewport_placeholder_test.cpp)
alcedo_register_test_target(EditorViewportPlaceholderTest ui)

def_ui_test(AlbumBackendImportTest   album_backend_import_test.cpp)
def_ui_test(ProjectMaintenanceModelTest project_maintenance_model_test.cpp)
alcedo_register_test_target(ProjectMaintenanceModelTest ui)
def_ui_test(ProjectMaintenanceControllerTest project_maintenance_controller_test.cpp)
target_link_libraries(ProjectMaintenanceControllerTest PRIVATE AutomationHostLib)
alcedo_register_test_target(ProjectMaintenanceControllerTest ui)
alcedo_register_test_target(AlbumBackendImportTest ui)

def_ui_test(AlbumBackendProjectTest  album_backend_project_test.cpp)
alcedo_register_test_target(AlbumBackendProjectTest ui)

# CLIP model install, cancel, and remove per profile, and activation per project (AI Models
# plan, AM3).
def_ui_test(ClipModelInstallActivationTest clip_model_install_activation_test.cpp)
target_compile_definitions(ClipModelInstallActivationTest PRIVATE
    ALCEDO_RPC_FAKE_ARIA2_PATH="$<TARGET_FILE:DownloadServiceRpcFakeAria2>")
add_dependencies(ClipModelInstallActivationTest DownloadServiceRpcFakeAria2)
alcedo_register_test_target(ClipModelInstallActivationTest ui)

def_ui_test(AlbumBackendFolderTest   album_backend_folder_test.cpp)
alcedo_register_test_target(AlbumBackendFolderTest ui)

# Mounted folder rows and commands of FolderController (mounted_folder_plan.md, MF6 and MF8).
def_ui_test(FolderControllerMountTest   folder_controller_mount_test.cpp)
alcedo_register_test_target(FolderControllerMountTest ui)

def_ui_test(AlbumBackendImageDeleteTest album_backend_image_delete_test.cpp)
alcedo_register_test_target(AlbumBackendImageDeleteTest ui)

def_ui_test(AlbumBackendImageDetailsTest album_backend_image_details_test.cpp)
alcedo_register_test_target(AlbumBackendImageDetailsTest ui)

def_ui_test(AlbumBackendRatingTest album_backend_rating_test.cpp "ci_raw_flow")
alcedo_register_test_target(AlbumBackendRatingTest ui)

# Library color labels and the Delete mark (#769).
def_ui_test(AlbumBackendLibraryMarksTest album_backend_library_marks_test.cpp)
alcedo_register_test_target(AlbumBackendLibraryMarksTest ui)

def_ui_test(AlbumBackendThumbnailTest album_backend_thumbnail_test.cpp)
# display_destination_test_support.hpp builds the P3 test profile with LittleCMS.
target_link_libraries(AlbumBackendThumbnailTest PRIVATE lcms2::lcms2)
alcedo_register_test_target(AlbumBackendThumbnailTest ui)

def_ui_test(AlbumBackendStatsFilterTest album_backend_stats_filter_test.cpp)
alcedo_register_test_target(AlbumBackendStatsFilterTest ui)

# Phase S5 (library search): search worker coalescing and search SQL off the UI thread.
def_ui_test(SearchRequestWorkerTest search_request_worker_test.cpp)
alcedo_register_test_target(SearchRequestWorkerTest ui)

# Automation AU13: routing, request matching, and the result window of the global search.
def_ui_test(SearchSessionTest search_session_test.cpp)
alcedo_register_test_target(SearchSessionTest ui)

def_ui_test(AlbumBackendSearchWorkerTest album_backend_search_worker_test.cpp)
alcedo_register_test_target(AlbumBackendSearchWorkerTest ui)

# Library sort, group, and import time (album_sort_group_and_import_time_plan.md, Phase 2):
# section projection geometry, and the one library query path of LibraryModule.
def_ui_test(AlbumSectionModelTest album_section_model_test.cpp)
def_ui_test(LibraryStackLayoutTest library_stack_layout_test.cpp)
alcedo_register_test_target(LibraryStackLayoutTest ui)
def_ui_test(LibraryPhotoStackIntegrationTest library_photo_stack_integration_test.cpp)
alcedo_register_test_target(LibraryPhotoStackIntegrationTest ui)

add_executable(PhotoStackDisclosureTest
    ${ALCEDO_TEST_ROOT}/ui/photo_stack_disclosure_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp)
target_include_directories(PhotoStackDisclosureTest PRIVATE ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(PhotoStackDisclosureTest PRIVATE AppTheme GTest::gtest
    Qt6::Test Qt6::Core Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::QuickEffects Qt6::Widgets)
target_compile_definitions(PhotoStackDisclosureTest PRIVATE
    ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
    ALCEDO_STACK_ZH_CN_QM_FILE="${CMAKE_BINARY_DIR}/alcedo_studio/src/alcedo_main_zh_CN.qm")
qt_add_resources(PhotoStackDisclosureTest "photo_stack_icons"
    PREFIX "/" BASE "${CMAKE_SOURCE_DIR}/alcedo_studio/src/config"
    FILES "${CMAKE_SOURCE_DIR}/alcedo_studio/src/config/panel_icons/photo-stack.svg")
add_dependencies(PhotoStackDisclosureTest alcedo_main_lrelease)
alcedo_ui_gtest_discover_tests(PhotoStackDisclosureTest TEST_PREFIX "PhotoStackDisclosureTest.")
alcedo_register_test_target(PhotoStackDisclosureTest ui)

def_ui_test(LibraryStackActionsTest library_stack_actions_test.cpp)
alcedo_register_test_target(LibraryStackActionsTest ui)

# The production close dialog needs QApplication; the service tests use QCoreApplication.
add_executable(ProjectStackSaveDialogTest
    ${ALCEDO_TEST_ROOT}/ui/project_stack_save_dialog_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp)
target_include_directories(ProjectStackSaveDialogTest
    PRIVATE ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_compile_definitions(ProjectStackSaveDialogTest PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}")
target_link_libraries(ProjectStackSaveDialogTest PRIVATE AppTheme GTest::gtest
    Qt6::Core Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::QuickEffects Qt6::Widgets)
alcedo_ui_gtest_discover_tests(ProjectStackSaveDialogTest TEST_PREFIX "ProjectStackSaveDialogTest.")
alcedo_register_test_target(ProjectStackSaveDialogTest ui)

def_ui_test(ProjectStackSaveTest project_stack_save_test.cpp)
alcedo_register_test_target(ProjectStackSaveTest ui)

def_ui_test(PhotoStackControllerTest photo_stack_controller_test.cpp)
alcedo_register_test_target(PhotoStackControllerTest ui)

def_ui_test(LibraryDisplayModelTest library_display_model_test.cpp)
target_sources(LibraryDisplayModelTest PRIVATE ${ALCEDO_TEST_ROOT}/ui/library_display_publication_test.cpp)
alcedo_register_test_target(LibraryDisplayModelTest ui)
alcedo_register_test_target(AlbumSectionModelTest ui)
# Issue 745: justified-rows Library layout geometry, its window model, and the layout setting.
def_ui_test(JustifiedLayoutTest justified_layout_test.cpp)
alcedo_register_test_target(JustifiedLayoutTest ui)
# Issue 1077: the default action of Import Folder.
def_ui_test(LibraryBehaviorPreferencesTest library_behavior_preferences_test.cpp)
alcedo_register_test_target(LibraryBehaviorPreferencesTest ui)
def_ui_test(AlbumBackendLibraryQueryTest album_backend_library_query_test.cpp)
alcedo_register_test_target(AlbumBackendLibraryQueryTest ui)

# Benchmark only (#1580): reads ALCEDO_LIBRARY_PAGE_BENCH_FILE and is not registered with ctest.
# Run it in the Release build.
add_executable(LibraryPageReadBenchmark ${ALCEDO_TEST_ROOT}/ui/library_page_read_benchmark.cpp)
target_include_directories(LibraryPageReadBenchmark
    PUBLIC ${ALCEDO_INCLUDE_DIR} PRIVATE ${ALCEDO_TEST_DIR})
target_link_libraries(LibraryPageReadBenchmark
    PRIVATE AlcedoInProcessTestMain AlbumBackendLib GTest::gtest Qt6::Core)
alcedo_register_test_target(LibraryPageReadBenchmark ui)

def_ui_test(AlbumBackendI18nTest album_backend_i18n_test.cpp)
alcedo_register_test_target(AlbumBackendI18nTest ui)

def_ui_test(AlbumBackendCiWorkflowTest album_backend_ci_workflow_test.cpp "ci_raw_flow")
alcedo_register_test_target(AlbumBackendCiWorkflowTest ui)

def_ui_test(AlbumBackendBackgroundTaskTest album_backend_background_task_test.cpp)
alcedo_register_test_target(AlbumBackendBackgroundTaskTest ui)

def_ui_test(AlbumBackendInteractionPolicyTest album_backend_interaction_policy_test.cpp "interaction_policy")
alcedo_register_test_target(AlbumBackendInteractionPolicyTest ui)

# Directory watchers of the mounted folders (mounted_folder_plan.md, MF7, P11) on real
# temporary directories.
def_ui_test(MountDirectoryWatcherTest mount_directory_watcher_test.cpp "mounted_folder")
target_link_libraries(MountDirectoryWatcherTest PRIVATE MountDirectoryWatcher)
alcedo_register_test_target(MountDirectoryWatcherTest ui)

# Scan triggers of the mounted folders (mounted_folder_plan.md, MF7): the trigger rules with a
# test clock, and the platform watcher on a real directory and project database.
def_ui_test(MountScanCoordinatorTest mount_scan_coordinator_test.cpp "mounted_folder")
target_link_libraries(MountScanCoordinatorTest PRIVATE MountScanCoordinator OpenImageIO::OpenImageIO)
alcedo_copy_duckdb_fts_extension(MountScanCoordinatorTest)
alcedo_register_test_target(MountScanCoordinatorTest ui)

def_ui_test(AgentControlOwnerTest agent_control_owner_test.cpp "interaction_policy")
alcedo_register_test_target(AgentControlOwnerTest ui)

# The place that receives the error records and selects their display position (#1299).
def_ui_test(ErrorRecordServiceTest error_record_service_test.cpp)
alcedo_register_test_target(ErrorRecordServiceTest ui)

def_ui_test(ApplicationModuleHostLifecycleTest application_module_host_lifecycle_test.cpp)
alcedo_register_test_target(ApplicationModuleHostLifecycleTest ui)

def_ui_test(ApplicationModuleHostShutdownTest application_module_host_shutdown_test.cpp)
alcedo_register_test_target(ApplicationModuleHostShutdownTest ui)

def_ui_test(ApplicationModuleHostIdleTest application_module_host_idle_test.cpp)
alcedo_register_test_target(ApplicationModuleHostIdleTest ui)

# Project launch and close owners moved out of QML (automation plan AU4).
def_ui_test(ApplicationCloseCoordinatorTest application_close_coordinator_test.cpp)
alcedo_register_test_target(ApplicationCloseCoordinatorTest ui)
def_ui_test(ProjectLaunchCoordinatorTest project_launch_coordinator_test.cpp)
alcedo_register_test_target(ProjectLaunchCoordinatorTest ui)
def_ui_test(ProjectModuleTest project_module_close_test.cpp)
alcedo_register_test_target(ProjectModuleTest ui)
# Import name filters read by the QML file dialog (automation plan AU5).
def_ui_test(ImportExportHandlerTest import_export_handler_test.cpp)
alcedo_register_test_target(ImportExportHandlerTest ui)
# Library selection and the delete and rating rules moved out of QML (automation plan AU6).
def_ui_test(LibrarySelectionTest library_selection_test.cpp)
alcedo_register_test_target(LibrarySelectionTest ui)
def_ui_test(LibraryMutationOperationsTest library_mutation_operations_test.cpp)
alcedo_register_test_target(LibraryMutationOperationsTest ui)
# Export recipe rules, the export queue, and the file name pattern check moved out of QML
# (automation plan AU12).
def_ui_test(ExportRecipeBuilderTest export_recipe_builder_test.cpp)
alcedo_register_test_target(ExportRecipeBuilderTest ui)
def_ui_test(ExportQueueTest export_queue_test.cpp)
alcedo_register_test_target(ExportQueueTest ui)
def_ui_test(ExportNamePatternTest export_name_pattern_test.cpp)
alcedo_register_test_target(ExportNamePatternTest ui)

def_ui_test(AdjustmentTransferDialogModelTest adjustment_transfer_dialog_model_test.cpp)
alcedo_register_test_target(AdjustmentTransferDialogModelTest ui)

def_ui_test(AdjustmentTransferControllerTest adjustment_transfer_controller_test.cpp)
alcedo_register_test_target(AdjustmentTransferControllerTest ui)

# Preset commands of the Versions panel (edit presets plan, PS2).
def_ui_test(PresetControllerTest preset_controller_test.cpp)
alcedo_register_test_target(PresetControllerTest ui)

# Apply Preset for many photos and the dialog previews of a library photo (edit presets plan, PS4).
def_ui_test(PresetApplyTargetsTest preset_apply_targets_test.cpp)
alcedo_register_test_target(PresetApplyTargetsTest ui)

# Preset browser previews of the open photo (edit presets plan, PS3).
def_ui_test(PresetPreviewControllerTest preset_preview_controller_test.cpp)
target_link_libraries(PresetPreviewControllerTest PRIVATE BrowserPreviewImage)
alcedo_register_test_target(PresetPreviewControllerTest ui)

# Phase 0: deterministic editor RHI checks (backend parse, fixtures, lease schema).
add_executable(EditorRhiBackendTypesTest
    ${ALCEDO_TEST_ROOT}/ui/editor_rhi_backend_types_test.cpp
)
target_include_directories(EditorRhiBackendTypesTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(EditorRhiBackendTypesTest PRIVATE
    EditorRhiBackendTypes
    GTest::gtest_main
    Qt6::Core
)
alcedo_ui_gtest_discover_tests(EditorRhiBackendTypesTest TEST_PREFIX "EditorRhiBackendTypesTest.")
alcedo_register_test_target(EditorRhiBackendTypesTest ui)

# The Vulkan start check in a child process (#1302): the evaluation, the saved pass, a failure that
# stores nothing (#1409), the removal of the start override (#1409) and the session marker (#1410)
# of older versions, and the child run with a shell child.
add_executable(VulkanStartCheckTest
    ${ALCEDO_TEST_ROOT}/ui/vulkan_start_check_test.cpp
)
target_include_directories(VulkanStartCheckTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(VulkanStartCheckTest PRIVATE
    EditorBackendStartCheck
    ErrorRecord
    GTest::gtest_main
    Qt6::Core
)
alcedo_ui_gtest_discover_tests(VulkanStartCheckTest TEST_PREFIX "VulkanStartCheckTest.")
alcedo_register_test_target(VulkanStartCheckTest ui)

# The same check with alcedo-gpu-check on the GPU: the pass, the pipeline cache file, and the test
# switch of the child (crash, hang, wrong image).
if(TARGET alcedo_gpu_check AND ALCEDO_VULKAN_ENABLED)
  add_executable(VulkanStartCheckGpuTest
      ${ALCEDO_TEST_ROOT}/ui/vulkan_start_check_gpu_test.cpp
  )
  target_include_directories(VulkanStartCheckGpuTest PUBLIC ${ALCEDO_INCLUDE_DIR})
  target_link_libraries(VulkanStartCheckGpuTest PRIVATE
      EditorBackendStartCheck
      ErrorRecord
      GTest::gtest_main
      Qt6::Core
  )
  target_compile_definitions(VulkanStartCheckGpuTest PRIVATE
      ALCEDO_GPU_CHECK_PATH="$<TARGET_FILE:alcedo_gpu_check>")
  add_dependencies(VulkanStartCheckGpuTest alcedo_gpu_check)
  alcedo_ui_gtest_discover_tests(VulkanStartCheckGpuTest TEST_PREFIX "VulkanStartCheckGpuTest."
      PROPERTIES LABELS "gpu;vulkan")
  alcedo_register_test_target(VulkanStartCheckGpuTest gpu)
endif()

# Phase 0: maintained GPU presentation harness (manual / CI GPU workers).
if(TARGET EditorRhiHarness)
  if(WIN32 AND ALCEDO_VULKAN_ENABLED)
    # Phase VK18 of #1036: the production viewport on Qt Quick Vulkan with the Vulkan lease adapter.
    foreach(_vk_case IN ITEMS lease-presentation continuous-submit hide-show minimize-restore
                              renderer-recreation)
      string(REPLACE "-" ";" _vk_words "${_vk_case}")
      set(_vk_name "")
      foreach(_vk_word IN LISTS _vk_words)
        string(SUBSTRING "${_vk_word}" 0 1 _vk_first)
        string(SUBSTRING "${_vk_word}" 1 -1 _vk_rest)
        string(TOUPPER "${_vk_first}" _vk_first)
        string(APPEND _vk_name "${_vk_first}${_vk_rest}")
      endforeach()
      add_test(NAME EditorRhiHarness.VulkanProduction${_vk_name}
        COMMAND EditorRhiHarness --case=production-${_vk_case}
      )
      set_tests_properties(EditorRhiHarness.VulkanProduction${_vk_name} PROPERTIES
        LABELS "gpu;editor_rhi;vulkan;production"
        WORKING_DIRECTORY $<TARGET_FILE_DIR:EditorRhiHarness>
      )
    endforeach()
  endif()
endif()

add_executable(GlobalSearchDialogQmlTest
    ${ALCEDO_TEST_ROOT}/ui/global_search_dialog_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(GlobalSearchDialogQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(GlobalSearchDialogQmlTest
    PRIVATE
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(GlobalSearchDialogQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_ui_gtest_discover_tests(GlobalSearchDialogQmlTest TEST_PREFIX "GlobalSearchDialogQmlTest.")
alcedo_register_test_target(GlobalSearchDialogQmlTest ui)

# Library sort, group, and section view QML (album_sort_group_and_import_time_plan.md, Phase 3).
add_executable(AlbumSectionQmlTest
    ${ALCEDO_TEST_ROOT}/ui/album_section_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(AlbumSectionQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(AlbumSectionQmlTest
    PRIVATE
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(AlbumSectionQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_ui_gtest_discover_tests(AlbumSectionQmlTest TEST_PREFIX "AlbumSectionQmlTest.")
alcedo_register_test_target(AlbumSectionQmlTest ui)

# Library tile layer (#1550): a frame on a real graphics device shows the rounded corners, the
# selection outline, and the Delete mark. The test has its own main: the offscreen plugin gives
# the software scene graph, which draws no custom material. It never shows a window.
add_executable(LibraryTileLayerRenderTest
    ${ALCEDO_TEST_ROOT}/ui/library_tile_layer_render_test.cpp
)
target_include_directories(LibraryTileLayerRenderTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(LibraryTileLayerRenderTest
    PRIVATE
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
        Qt6::Gui
        Qt6::Qml
        Qt6::Quick
        Qt6::Test
        Qt6::Widgets
)
alcedo_ui_gtest_discover_tests(LibraryTileLayerRenderTest
    TEST_PREFIX "LibraryTileLayerRenderTest."
    PROPERTIES LABELS "workspace_qml;library_grid")
alcedo_register_test_target(LibraryTileLayerRenderTest ui)

# Library inspector button row QML (#731): Add to Export Queue opens the Export tab.
add_executable(LibraryInspectorActionsQmlTest
    ${ALCEDO_TEST_ROOT}/ui/library_inspector_actions_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(LibraryInspectorActionsQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(LibraryInspectorActionsQmlTest
    PRIVATE
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(LibraryInspectorActionsQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_ui_gtest_discover_tests(LibraryInspectorActionsQmlTest
    TEST_PREFIX "LibraryInspectorActionsQmlTest.")
alcedo_register_test_target(LibraryInspectorActionsQmlTest ui)

add_executable(MainQmlWorkflowTest
    ${ALCEDO_TEST_ROOT}/ui/main_qml_workflow_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(MainQmlWorkflowTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(MainQmlWorkflowTest
    PRIVATE
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(MainQmlWorkflowTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_ui_gtest_discover_tests(MainQmlWorkflowTest TEST_PREFIX "MainQmlWorkflowTest.")
alcedo_register_test_target(MainQmlWorkflowTest ui)
alcedo_link_quickqanava_qml(MainQmlWorkflowTest)

# The folder section of the Library view (issue #1009) in the production Main.qml, over real
# mounts.
add_executable(LibraryFolderSectionQmlTest
    ${ALCEDO_TEST_ROOT}/ui/library_folder_section_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(LibraryFolderSectionQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(LibraryFolderSectionQmlTest
    PRIVATE
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(LibraryFolderSectionQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_ui_gtest_discover_tests(LibraryFolderSectionQmlTest
    TEST_PREFIX "LibraryFolderSectionQmlTest.")
alcedo_register_test_target(LibraryFolderSectionQmlTest ui)
alcedo_link_quickqanava_qml(LibraryFolderSectionQmlTest)

# Phase 6C-5 Phase 6B: QML entry surfaces blocked during save and recovered after.
add_executable(EditorCheckpointQmlIntegrationTest
    ${ALCEDO_TEST_ROOT}/ui/editor_checkpoint_qml_integration_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/main_qml_test_fixture.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(EditorCheckpointQmlIntegrationTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(EditorCheckpointQmlIntegrationTest
    PRIVATE
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(EditorCheckpointQmlIntegrationTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_ui_gtest_discover_tests(EditorCheckpointQmlIntegrationTest
    TEST_PREFIX "EditorCheckpointQmlIntegrationTest."
    PROPERTIES LABELS "workspace_qml;interaction_policy")
alcedo_register_test_target(EditorCheckpointQmlIntegrationTest ui)
alcedo_link_quickqanava_qml(EditorCheckpointQmlIntegrationTest)

# Issue 747: the Library/editor switch on Main.qml runs no database read on the UI thread,
# and the hidden workspace keeps its size while the collections sidebar folds.
# Issue 751: the switch applies the sidebar at once and fades in; a manual toggle follows the
# sidebar edge per frame and defers the cache and render size to the end of the fold.
add_executable(EditorWorkspaceSwitchQmlTest
    ${ALCEDO_TEST_ROOT}/ui/editor_workspace_switch_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/main_qml_test_fixture.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(EditorWorkspaceSwitchQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(EditorWorkspaceSwitchQmlTest
    PRIVATE
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(EditorWorkspaceSwitchQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_ui_gtest_discover_tests(EditorWorkspaceSwitchQmlTest
    TEST_PREFIX "EditorWorkspaceSwitchQmlTest."
    PROPERTIES LABELS "workspace_qml")
alcedo_register_test_target(EditorWorkspaceSwitchQmlTest ui)
alcedo_link_quickqanava_qml(EditorWorkspaceSwitchQmlTest)

# WorkspaceShellTest is retired: its monolithic workspace coverage accumulated
# offscreen pointer/focus cases that cannot run reliably, so the suite is no
# longer built or registered. Focused replacement coverage lives in the
# dedicated *QmlTest targets below; workspace_shell_test.cpp stays in the tree
# until the cases are redesigned and split.

# Phase 7C: horizontal filmstrip model reuse, selection/focus, thumbnail pin
# lifetime, collapse scroll preservation, busy badges, and context-menu
# request forwarding to the shared Main-level image menu.
add_executable(EditorFilmstripQmlTest
    ${ALCEDO_TEST_ROOT}/ui/editor_filmstrip_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/editor_filmstrip_qml_test_main.cpp
)
target_include_directories(EditorFilmstripQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(EditorFilmstripQmlTest
    PRIVATE
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(EditorFilmstripQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_ui_gtest_discover_tests(EditorFilmstripQmlTest
    TEST_PREFIX "EditorFilmstripQmlTest."
    PROPERTIES LABELS "workspace_qml;editor_filmstrip"
)
alcedo_register_test_target(EditorFilmstripQmlTest ui)

# Issue 442 and 957: the editor checks its open image against the accepted, filtered
# Library list and keeps it in the filmstrip slot of an image outside the list
# (ImageActionsController list sync).
add_executable(EditorLibraryListSyncQmlTest
    ${ALCEDO_TEST_ROOT}/ui/editor_library_list_sync_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(EditorLibraryListSyncQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(EditorLibraryListSyncQmlTest
    PRIVATE
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::Widgets
)
target_compile_definitions(EditorLibraryListSyncQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_ui_gtest_discover_tests(EditorLibraryListSyncQmlTest
    TEST_PREFIX "EditorLibraryListSyncQmlTest."
    PROPERTIES LABELS "workspace_qml;editor_filmstrip"
)
alcedo_register_test_target(EditorLibraryListSyncQmlTest ui)

# Issue 957: the image context menu of the Library grid and the editor filmstrip targets the
# whole selection when it holds the clicked image, and the clicked image alone otherwise.
add_executable(ImageContextMenuTargetsQmlTest
    ${ALCEDO_TEST_ROOT}/ui/image_context_menu_targets_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(ImageContextMenuTargetsQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(ImageContextMenuTargetsQmlTest
    PRIVATE
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::Widgets
)
target_compile_definitions(ImageContextMenuTargetsQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_ui_gtest_discover_tests(ImageContextMenuTargetsQmlTest
    TEST_PREFIX "ImageContextMenuTargetsQmlTest."
    PROPERTIES LABELS "workspace_qml;editor_filmstrip"
)
alcedo_register_test_target(ImageContextMenuTargetsQmlTest ui)

# Production QML handlers whose C++ signal starts with an upper-case letter (delete and rating
# results, export end, accelerator preparation), driven through C++ fakes with the production
# signal names.
add_executable(UppercaseSignalQmlHandlersTest
    ${ALCEDO_TEST_ROOT}/ui/uppercase_signal_qml_handlers_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(UppercaseSignalQmlHandlersTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(UppercaseSignalQmlHandlersTest
    PRIVATE
        AlbumBackendLib
        AppTheme
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(UppercaseSignalQmlHandlersTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_ui_gtest_discover_tests(UppercaseSignalQmlHandlersTest
    TEST_PREFIX "UppercaseSignalQmlHandlersTest."
    PROPERTIES LABELS "workspace_qml"
)
alcedo_register_test_target(UppercaseSignalQmlHandlersTest ui)

# Issue #710: the Saved AI Keys settings page and the launch reminder, driven through a fake
# profile controller with the names of AiProviderProfileController.
add_executable(SavedAiKeysPanelQmlTest
    ${ALCEDO_TEST_ROOT}/ui/saved_ai_keys_panel_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(SavedAiKeysPanelQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(SavedAiKeysPanelQmlTest
    PRIVATE
        AiProviderProfile
        AppTheme
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(SavedAiKeysPanelQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_ui_gtest_discover_tests(SavedAiKeysPanelQmlTest
    TEST_PREFIX "SavedAiKeysPanelQmlTest."
    PROPERTIES LABELS "workspace_qml"
)
alcedo_register_test_target(SavedAiKeysPanelQmlTest ui)

# Phase A2: RegisteredShortcut wrapper behavior (scope checks, editable-focus
# suppression, live rebinding, auto-repeat) without booting the full shell.
add_executable(RegisteredShortcutQmlTest
    ${ALCEDO_TEST_ROOT}/ui/registered_shortcut_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(RegisteredShortcutQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(RegisteredShortcutQmlTest
    PRIVATE
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::Widgets
)
target_compile_definitions(RegisteredShortcutQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_ui_gtest_discover_tests(RegisteredShortcutQmlTest
    TEST_PREFIX "RegisteredShortcutQmlTest."
    PROPERTIES LABELS "workspace_qml;registered_shortcut"
)
alcedo_register_test_target(RegisteredShortcutQmlTest ui)

# Phase B1: Settings > Keyboard grouped registry rows plus capture, conflict,
# clear/restore, persistence-failure, and live-rebind interaction. The panel
# harness loads KeyboardSettingsPanel/ShortcutCaptureField from source; the
# dialog harness hosts the production SettingDialog on ApplicationModuleHost.
add_executable(ShortcutSettingsQmlTest
    ${ALCEDO_TEST_ROOT}/ui/shortcut_settings_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(ShortcutSettingsQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(ShortcutSettingsQmlTest
    PRIVATE
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(ShortcutSettingsQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_ui_gtest_discover_tests(ShortcutSettingsQmlTest
    TEST_PREFIX "ShortcutSettingsQmlTest."
    PROPERTIES LABELS "workspace_qml;shortcut_settings"
)
alcedo_register_test_target(ShortcutSettingsQmlTest ui)

# LUT library plan L6B: Settings > LUTs on the production SettingDialog and module
# host with a temporary library root, a counted local signed feed, and a held
# downloader (feed checks per Settings opening, package actions, folder choices).
add_executable(LutSettingsQmlTest
    ${ALCEDO_TEST_ROOT}/ui/lut_settings_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(LutSettingsQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(LutSettingsQmlTest
    PRIVATE
        AlbumBackendLib
        unofficial::ed25519::ed25519
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(LutSettingsQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_ui_gtest_discover_tests(LutSettingsQmlTest
    TEST_PREFIX "LutSettingsQmlTest."
    PROPERTIES LABELS "workspace_qml;lut_settings"
)
alcedo_register_test_target(LutSettingsQmlTest ui)

# Library color labels L2 (#770): Settings > Library > Color Labels on the production
# SettingDialog and module host with isolated QSettings (typed names, reset glyph, restart).
add_executable(LibraryColorLabelSettingsQmlTest
    ${ALCEDO_TEST_ROOT}/ui/library_color_label_settings_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(LibraryColorLabelSettingsQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(LibraryColorLabelSettingsQmlTest
    PRIVATE
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(LibraryColorLabelSettingsQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_ui_gtest_discover_tests(LibraryColorLabelSettingsQmlTest
    TEST_PREFIX "LibraryColorLabelSettingsQmlTest."
    PROPERTIES LABELS "workspace_qml;library_settings"
)
alcedo_register_test_target(LibraryColorLabelSettingsQmlTest ui)

# Settings > Default Behavior > RAW Import (#920) on the production SettingDialog and module host:
# the rows follow the section model, the preview takes no input, and Done writes the look.
add_executable(RawImportLookSettingsQmlTest
    ${ALCEDO_TEST_ROOT}/ui/raw_import_look_settings_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(RawImportLookSettingsQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(RawImportLookSettingsQmlTest
    PRIVATE
        AlbumBackendLib
        RawImportLookSettings
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(RawImportLookSettingsQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_ui_gtest_discover_tests(RawImportLookSettingsQmlTest
    TEST_PREFIX "RawImportLookSettingsQmlTest."
    PROPERTIES LABELS "workspace_qml;settings;import_look"
)
alcedo_register_test_target(RawImportLookSettingsQmlTest ui)

# Settings > About and the Settings type scale (#824) on the production SettingDialog and module
# host: Open Log Folder with a file-manager stand-in, theme type tokens on every page, and the
# README acknowledgement links on About.
add_executable(SettingsAboutQmlTest
    ${ALCEDO_TEST_ROOT}/ui/settings_about_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
    ${ALCEDO_SRC_DIR}/config/resource.qrc
)
target_include_directories(SettingsAboutQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(SettingsAboutQmlTest
    PRIVATE
        AlbumBackendLib
        AppDiagnostics
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(SettingsAboutQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_ui_gtest_discover_tests(SettingsAboutQmlTest
    TEST_PREFIX "SettingsAboutQmlTest."
    PROPERTIES LABELS "workspace_qml;settings"
)
alcedo_register_test_target(SettingsAboutQmlTest ui)

# AI Models plan AM4: Settings > AI Models on the production SettingDialog and module host with
# the signed AI model test feed and a held downloader (feed check per page opening, download
# statement), and the page alone with CLIP stand-ins (active border, Activate, Remove).
add_executable(AiModelsSettingsQmlTest
    ${ALCEDO_TEST_ROOT}/ui/ai_models_settings_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(AiModelsSettingsQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(AiModelsSettingsQmlTest
    PRIVATE
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(AiModelsSettingsQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
    PRIVATE ALCEDO_AI_MODEL_PACKAGE_FIXTURE_DIR="${ALCEDO_TEST_ROOT}/resources/ai_model_packages"
)
alcedo_ui_gtest_discover_tests(AiModelsSettingsQmlTest
    TEST_PREFIX "AiModelsSettingsQmlTest."
    PROPERTIES LABELS "workspace_qml;ai_models_settings"
)
alcedo_register_test_target(AiModelsSettingsQmlTest ui)

# Issue #762: Settings > Local Content Recognition and the AI label dialog alone, with a QML
# stand-in for the label controller (counts, split bar, short photo counts, generate buttons,
# progress and remaining time, model row, dialog prompt and progress, page height).
add_executable(SemanticSettingsQmlTest
    ${ALCEDO_TEST_ROOT}/ui/semantic_settings_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(SemanticSettingsQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(SemanticSettingsQmlTest
    PRIVATE
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
set_target_properties(SemanticSettingsQmlTest PROPERTIES AUTOMOC ON)
target_compile_definitions(SemanticSettingsQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_ui_gtest_discover_tests(SemanticSettingsQmlTest
    TEST_PREFIX "SemanticSettingsQmlTest."
    PROPERTIES LABELS "workspace_qml;semantic_settings"
)
alcedo_register_test_target(SemanticSettingsQmlTest ui)

# Phase 6A: typed adjustment models (no GPU/QML rendering; QSignalSpy drives the
# debounce timer deterministically via the event loop).
add_executable(EditorAdjustmentModelTest
    ${ALCEDO_TEST_ROOT}/ui/editor_adjustment_model_test.cpp
)
target_include_directories(EditorAdjustmentModelTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(EditorAdjustmentModelTest
  PRIVATE
    AlcedoInProcessTestMain
    AlbumBackendLib
    EditorSessionService
    GTest::gtest
    Qt6::Core
    Qt6::Gui
    Qt6::Qml
    Qt6::Quick
    Qt6::Test
    Qt6::Widgets
)
alcedo_ui_gtest_discover_tests(EditorAdjustmentModelTest TEST_PREFIX "EditorAdjustmentModelTest.")
alcedo_register_test_target(EditorAdjustmentModelTest ui)

# Rows and selections of the Camera Profile combo of the RAW panel (DCP plan C5). Synthetic DCP
# files in a scratch folder; no GPU and no QML.
add_executable(EditorCameraProfileListModelTest
    ${ALCEDO_TEST_ROOT}/ui/editor_camera_profile_list_model_test.cpp
)
target_include_directories(EditorCameraProfileListModelTest PUBLIC ${ALCEDO_INCLUDE_DIR}
    ${ALCEDO_TEST_DIR} ${ALCEDO_TEST_ROOT})
target_link_libraries(EditorCameraProfileListModelTest
  PRIVATE
    AlcedoInProcessTestMain
    AlbumBackendLib
    CameraProfileLibraryService
    DcpCameraProfileBinding
    GTest::gtest
    Qt6::Core
    Qt6::Qml
    Qt6::Test
)
alcedo_ui_gtest_discover_tests(EditorCameraProfileListModelTest
    TEST_PREFIX "EditorCameraProfileListModelTest.")
alcedo_register_test_target(EditorCameraProfileListModelTest ui)

# Slider-to-history-to-coordinator ownership boundaries. Uses a latch-blocked
# renderer and the live Mini-Git history port; no GPU.
add_executable(EditorSerialInputBoundaryTest
    ${ALCEDO_TEST_ROOT}/ui/editor_serial_input_boundary_test.cpp
)
target_include_directories(EditorSerialInputBoundaryTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(EditorSerialInputBoundaryTest
  PRIVATE
    AlcedoInProcessTestMain
    AlbumBackendLib
    EditorSessionService
    EditPipeline
    PipelineHistory
    EditorAdjustmentPipeline
    EditorPipelineCommandService
    EditorSessionEditController
    GTest::gtest
    Qt6::Core
    Qt6::Gui
    Qt6::Qml
    Qt6::Quick
    Qt6::Test
    Qt6::Widgets
)
alcedo_ui_gtest_discover_tests(EditorSerialInputBoundaryTest
    TEST_PREFIX "EditorSerialInputBoundaryTest."
    PROPERTIES LABELS "editor_session"
)
alcedo_register_test_target(EditorSerialInputBoundaryTest ui)

# Phase 6A: shared QML adjustment controls. Loads the controls from source via
# an inline harness; a RecordingSubmitter stands in for editorSession.
add_executable(EditorAdjustmentControlQmlTest
    ${ALCEDO_TEST_ROOT}/ui/editor_adjustment_control_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(EditorAdjustmentControlQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(EditorAdjustmentControlQmlTest
    PRIVATE
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(EditorAdjustmentControlQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_ui_gtest_discover_tests(EditorAdjustmentControlQmlTest TEST_PREFIX "EditorAdjustmentControlQmlTest.")
alcedo_register_test_target(EditorAdjustmentControlQmlTest ui)

# Phase 7A / Phase 6: Versions panel (inline draft, outline selection, trash).
set(ALCEDO_HISTORY_VERSIONS_RAIL_QML_HARNESS
    ${ALCEDO_TEST_ROOT}/ui/editor_history_versions_rail_qml_harness.cpp
    ${ALCEDO_TEST_ROOT}/ui/editor_history_versions_rail_qml_harness.hpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)

add_executable(EditorVersionsPanelQmlTest
    ${ALCEDO_TEST_ROOT}/ui/editor_versions_panel_qml_test.cpp
    ${ALCEDO_HISTORY_VERSIONS_RAIL_QML_HARNESS}
)
target_include_directories(EditorVersionsPanelQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
    PRIVATE ${ALCEDO_TEST_ROOT}/ui
)
target_link_libraries(EditorVersionsPanelQmlTest
    PRIVATE
        AlbumBackendLib
        QuickQanava
        QuickQanavaplugin
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(EditorVersionsPanelQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_ui_gtest_discover_tests(EditorVersionsPanelQmlTest
    TEST_PREFIX "EditorVersionsPanelQmlTest."
    PROPERTIES LABELS "workspace_qml;editor_history;editor_versions")
alcedo_register_test_target(EditorVersionsPanelQmlTest ui)

# Phase 7A / Phase 6: History transactions panel (toolbar, Branch Here, recovery).
add_executable(EditorHistoryTransactionsPanelQmlTest
    ${ALCEDO_TEST_ROOT}/ui/editor_history_transactions_panel_qml_test.cpp
    ${ALCEDO_HISTORY_VERSIONS_RAIL_QML_HARNESS}
)
target_include_directories(EditorHistoryTransactionsPanelQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
    PRIVATE ${ALCEDO_TEST_ROOT}/ui
)
target_link_libraries(EditorHistoryTransactionsPanelQmlTest
    PRIVATE
        AlbumBackendLib
        QuickQanava
        QuickQanavaplugin
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(EditorHistoryTransactionsPanelQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_ui_gtest_discover_tests(EditorHistoryTransactionsPanelQmlTest
    TEST_PREFIX "EditorHistoryTransactionsPanelQmlTest."
    PROPERTIES LABELS "workspace_qml;editor_history")
alcedo_register_test_target(EditorHistoryTransactionsPanelQmlTest ui)

# Phase 7A R6: History/Versions rail lifecycle (Loader body, scroll restore, fold).
add_executable(EditorHistoryVersionsRailLifecycleQmlTest
    ${ALCEDO_TEST_ROOT}/ui/editor_history_versions_rail_lifecycle_qml_test.cpp
    ${ALCEDO_HISTORY_VERSIONS_RAIL_QML_HARNESS}
)
target_include_directories(EditorHistoryVersionsRailLifecycleQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
    PRIVATE ${ALCEDO_TEST_ROOT}/ui
)
target_link_libraries(EditorHistoryVersionsRailLifecycleQmlTest
    PRIVATE
        AlbumBackendLib
        QuickQanava
        QuickQanavaplugin
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(EditorHistoryVersionsRailLifecycleQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_ui_gtest_discover_tests(EditorHistoryVersionsRailLifecycleQmlTest
    TEST_PREFIX "EditorHistoryVersionsRailLifecycleQmlTest."
    PROPERTIES LABELS "workspace_qml;editor_history;editor_versions")
alcedo_register_test_target(EditorHistoryVersionsRailLifecycleQmlTest ui)

# QuickQanava production integration: static-module initialization, a
# Loader-owned graph, and repeated graph object teardown/recreation.
add_executable(QuickQanavaProductionIntegrationTest
    ${ALCEDO_TEST_ROOT}/ui/quickqanava_production_integration_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(QuickQanavaProductionIntegrationTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
    PRIVATE ${ALCEDO_TEST_ROOT}/ui
)
target_link_libraries(QuickQanavaProductionIntegrationTest
    PRIVATE
        QuickQanava
        QuickQanavaplugin
        GTest::gtest
        Qt6::Core
        Qt6::Gui
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Widgets
)
alcedo_ui_gtest_discover_tests(QuickQanavaProductionIntegrationTest
    TEST_PREFIX "QuickQanavaProductionIntegrationTest."
    PROPERTIES LABELS "quickqanava;workspace_qml")
alcedo_register_test_target(QuickQanavaProductionIntegrationTest ui)

# Read-only Qan adapter: NodeId maps, ports, role updates, generation replacement.
add_executable(AlcedoQanGraphTest
    ${ALCEDO_TEST_ROOT}/ui/alcedo_qan_graph_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/alcedo_qan_graph_performance_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(AlcedoQanGraphTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
    PRIVATE ${ALCEDO_TEST_ROOT}/ui
)
target_link_libraries(AlcedoQanGraphTest
    PRIVATE
        AlcedoQanGraph
        QuickQanava
        QuickQanavaplugin
        EditorNodeGraphDraft
        GTest::gtest
        Qt6::Core
        Qt6::Gui
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(AlcedoQanGraphTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
set_target_properties(AlcedoQanGraphTest PROPERTIES AUTOMOC ON)
alcedo_ui_gtest_discover_tests(AlcedoQanGraphTest
    TEST_PREFIX "AlcedoQanGraphTest."
    PROPERTIES LABELS "quickqanava;editor_nodes")
alcedo_register_test_target(AlcedoQanGraphTest ui)

# Delegate cache ownership and engine/graph recreation without the node controller.
add_executable(QanDelegateLibraryTest
    ${ALCEDO_TEST_ROOT}/ui/qan_delegate_library_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(QanDelegateLibraryTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
    PRIVATE ${ALCEDO_TEST_ROOT}/ui
)
target_link_libraries(QanDelegateLibraryTest
    PRIVATE
        AlcedoQanGraph
        QuickQanava
        QuickQanavaplugin
        GTest::gtest
        Qt6::Core
        Qt6::Gui
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(QanDelegateLibraryTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
set_target_properties(QanDelegateLibraryTest PROPERTIES AUTOMOC ON)
alcedo_ui_gtest_discover_tests(QanDelegateLibraryTest
    TEST_PREFIX "QanDelegateLibraryTest."
    PROPERTIES LABELS "quickqanava;editor_nodes")
alcedo_register_test_target(QanDelegateLibraryTest ui)

# Alcedo node/endpoint/Mask-drawer delegates: VI bans, drawer fold, ports, icons.
add_executable(EditorNodeDelegateQmlTest
    ${ALCEDO_TEST_ROOT}/ui/editor_node_delegate_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(EditorNodeDelegateQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
    PRIVATE ${ALCEDO_TEST_ROOT}/ui
)
target_link_libraries(EditorNodeDelegateQmlTest
    PRIVATE
        AlcedoQanGraph
        QuickQanava
        QuickQanavaplugin
        GTest::gtest
        Qt6::Core
        Qt6::Gui
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(EditorNodeDelegateQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
set_target_properties(EditorNodeDelegateQmlTest PROPERTIES AUTOMOC ON)
alcedo_ui_gtest_discover_tests(EditorNodeDelegateQmlTest
    TEST_PREFIX "EditorNodeDelegateQmlTest."
    PROPERTIES LABELS "quickqanava;editor_nodes;workspace_qml")
alcedo_register_test_target(EditorNodeDelegateQmlTest ui)

# Nodes-page selection, layout store, and tool-page key tests (no Qan graph).
add_executable(EditorNodeSelectionLayoutTest
    ${ALCEDO_TEST_ROOT}/ui/editor_node_layout_store_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/editor_node_controller_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/editor_behavior_preferences_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(EditorNodeSelectionLayoutTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
    PRIVATE ${ALCEDO_TEST_ROOT}/ui
    PRIVATE ${ALCEDO_TEST_ROOT}/edit/graph
)
target_link_libraries(EditorNodeSelectionLayoutTest
    PRIVATE
        AlbumBackendLib
        EditorNodeGraphProjection
        GTest::gtest
        Qt6::Core
        Qt6::Gui
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::Widgets
)
target_compile_definitions(EditorNodeSelectionLayoutTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
set_target_properties(EditorNodeSelectionLayoutTest PROPERTIES AUTOMOC ON)
alcedo_ui_gtest_discover_tests(EditorNodeSelectionLayoutTest
    TEST_PREFIX "EditorNodeSelectionLayoutTest."
    PROPERTIES LABELS "editor_nodes;workspace_qml")
alcedo_register_test_target(EditorNodeSelectionLayoutTest ui)

# The RAW Import section model of Settings (#920): stored look, pending edits, apply as setters and
# key removals, rejected values, and the curve line of each Tone Curve preset.
add_executable(RawImportLookSettingsModelTest
    ${ALCEDO_TEST_ROOT}/ui/raw_import_look_settings_model_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(RawImportLookSettingsModelTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(RawImportLookSettingsModelTest
    PRIVATE
        AlbumBackendLib
        RawImportLookSettings
        GTest::gtest
        Qt6::Core
        Qt6::Gui
        Qt6::Test
        Qt6::Widgets
)
alcedo_ui_gtest_discover_tests(RawImportLookSettingsModelTest
    TEST_PREFIX "RawImportLookSettingsModelTest."
    PROPERTIES LABELS "settings;import_look")
alcedo_register_test_target(RawImportLookSettingsModelTest ui)

add_executable(MaskThumbnailCoordinatorTest
    ${ALCEDO_TEST_ROOT}/ui/mask_thumbnail_coordinator_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(MaskThumbnailCoordinatorTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
    PRIVATE ${ALCEDO_TEST_ROOT}/edit/graph
)
target_link_libraries(MaskThumbnailCoordinatorTest
    PRIVATE
        AlbumBackendLib
        EditorNodeGraphProjection
        MaskThumbnailService
        GTest::gtest
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
        Qt6::Test
)
set_target_properties(MaskThumbnailCoordinatorTest PROPERTIES AUTOMOC ON)
alcedo_ui_gtest_discover_tests(MaskThumbnailCoordinatorTest
    TEST_PREFIX "MaskThumbnailCoordinatorTest."
    PROPERTIES LABELS "editor_nodes")
alcedo_register_test_target(MaskThumbnailCoordinatorTest ui)

add_executable(ShortcutRegistryTest
    ${ALCEDO_TEST_ROOT}/ui/shortcut_registry_test.cpp
)
target_include_directories(ShortcutRegistryTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(ShortcutRegistryTest
    PRIVATE
        AlcedoInProcessTestMain
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
        Qt6::Gui
        Qt6::Qml
        Qt6::Test
)
set_target_properties(ShortcutRegistryTest PROPERTIES AUTOMOC ON)
alcedo_ui_gtest_discover_tests(ShortcutRegistryTest
    TEST_PREFIX "ShortcutRegistryTest."
    PROPERTIES LABELS "keyboard_shortcuts;workspace_qml")
alcedo_register_test_target(ShortcutRegistryTest ui)

# Nodes rail page: Loader lifetime, selection, layout restore, Fit, no render.
add_executable(EditorNodesPanelQmlTest
    ${ALCEDO_TEST_ROOT}/ui/editor_nodes_panel_qml_test.cpp
    ${ALCEDO_HISTORY_VERSIONS_RAIL_QML_HARNESS}
)
target_include_directories(EditorNodesPanelQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
    PRIVATE ${ALCEDO_TEST_ROOT}/ui
)
target_link_libraries(EditorNodesPanelQmlTest
    PRIVATE
        AlbumBackendLib
        AlcedoQanGraph
        QuickQanava
        QuickQanavaplugin
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(EditorNodesPanelQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
    PRIVATE ALCEDO_ZH_CN_QM_FILE="${CMAKE_BINARY_DIR}/alcedo_studio/src/alcedo_main_zh_CN.qm"
)
add_dependencies(EditorNodesPanelQmlTest alcedo_main_lrelease)
set_target_properties(EditorNodesPanelQmlTest PROPERTIES AUTOMOC ON)
alcedo_ui_gtest_discover_tests(EditorNodesPanelQmlTest
    TEST_PREFIX "EditorNodesPanelQmlTest."
    PROPERTIES LABELS "quickqanava;editor_nodes;workspace_qml")
alcedo_register_test_target(EditorNodesPanelQmlTest ui)

# Phase 7B: final-display identity stamping, stale-output rejection, and
# hidden/resume analyzer lifecycle.
add_executable(EditorScopeControllerTest
    ${ALCEDO_TEST_ROOT}/ui/editor_scope_controller_test.cpp
)
target_include_directories(EditorScopeControllerTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(EditorScopeControllerTest
    PRIVATE
        AlcedoInProcessTestMain
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
)
alcedo_ui_gtest_discover_tests(EditorScopeControllerTest
    TEST_PREFIX "EditorScopeControllerTest."
    PROPERTIES LABELS "workspace_qml;editor_scope")
alcedo_register_test_target(EditorScopeControllerTest ui)

# Inspect cards (#1379): layout rules, the editor/inspectCards settings round trip, and the scope
# mask union of the expanded cards.
add_executable(EditorInspectCardsModelTest
    ${ALCEDO_TEST_ROOT}/ui/editor_inspect_cards_model_test.cpp
)
target_include_directories(EditorInspectCardsModelTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(EditorInspectCardsModelTest
    PRIVATE
        AlcedoInProcessTestMain
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
)
alcedo_ui_gtest_discover_tests(EditorInspectCardsModelTest
    TEST_PREFIX "EditorInspectCardsModelTest."
    PROPERTIES LABELS "workspace_qml;editor_scope")
alcedo_register_test_target(EditorInspectCardsModelTest ui)

# Detail page (#1490): the region at 100 % for a pane, the device pixel ratio, the clamp
# to the crop, and the pan of the card image.
add_executable(DetailInspectRegionTest
    ${ALCEDO_TEST_ROOT}/ui/detail_inspect_region_test.cpp
)
target_include_directories(DetailInspectRegionTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(DetailInspectRegionTest
    PRIVATE
        AlcedoInProcessTestMain
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
)
alcedo_ui_gtest_discover_tests(DetailInspectRegionTest
    TEST_PREFIX "DetailInspectRegionTest."
    PROPERTIES LABELS "workspace_qml;editor_scope")
alcedo_register_test_target(DetailInspectRegionTest ui)

# Color probe (#1388): the numbering of the pins, the replacement of the oldest pin, and which
# readings land on which sample.
add_executable(EditorColorProbeModelTest
    ${ALCEDO_TEST_ROOT}/ui/editor_color_probe_model_test.cpp
)
target_include_directories(EditorColorProbeModelTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(EditorColorProbeModelTest
    PRIVATE
        AlcedoInProcessTestMain
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
)
alcedo_ui_gtest_discover_tests(EditorColorProbeModelTest
    TEST_PREFIX "EditorColorProbeModelTest."
    PROPERTIES LABELS "workspace_qml;editor_scope")
alcedo_register_test_target(EditorColorProbeModelTest ui)

# Color probe markers (#1388 step 2): the histogram bin, the waveform and RGB Parade cell, the
# Vectorscope cell, and the Navigator point of a sample.
add_executable(EditorScopeProbeMarkersTest
    ${ALCEDO_TEST_ROOT}/ui/editor_scope_probe_markers_test.cpp
)
target_include_directories(EditorScopeProbeMarkersTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(EditorScopeProbeMarkersTest
    PRIVATE
        AlcedoInProcessTestMain
        AlbumBackendLib
        EditScope
        GTest::gtest
        Qt6::Core
        Qt6::Gui
)
alcedo_ui_gtest_discover_tests(EditorScopeProbeMarkersTest
    TEST_PREFIX "EditorScopeProbeMarkersTest."
    PROPERTIES LABELS "workspace_qml;editor_scope")
alcedo_register_test_target(EditorScopeProbeMarkersTest ui)

# Tone Curve TC3 (issue #888): request, identity filter, and thread hand-off of the owner of the
# curve input histogram.
add_executable(EditorCurveHistogramControllerTest
    ${ALCEDO_TEST_ROOT}/ui/editor_curve_histogram_controller_test.cpp
)
target_include_directories(EditorCurveHistogramControllerTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(EditorCurveHistogramControllerTest
    PRIVATE
        AlcedoInProcessTestMain
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
        Qt6::Test
)
alcedo_ui_gtest_discover_tests(EditorCurveHistogramControllerTest
    TEST_PREFIX "EditorCurveHistogramControllerTest."
    PROPERTIES LABELS "workspace_qml;editor_tone_curve")
alcedo_register_test_target(EditorCurveHistogramControllerTest ui)

# Eyedroppers EY2 (issue #1458): arming, the left button, the pending point, the rejection of an
# unusable sample, and the disarm on a change of photograph.
add_executable(EditorEyedropperControllerTest
    ${ALCEDO_TEST_ROOT}/ui/editor_eyedropper_controller_test.cpp
)
target_include_directories(EditorEyedropperControllerTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(EditorEyedropperControllerTest
    PRIVATE
        AlcedoInProcessTestMain
        AlbumBackendLib
        GTest::gtest
        JSON
        Qt6::Core
        Qt6::Gui
        Qt6::Test
)
alcedo_ui_gtest_discover_tests(EditorEyedropperControllerTest
    TEST_PREFIX "EditorEyedropperControllerTest."
    PROPERTIES LABELS "workspace_qml;editor_eyedropper")
alcedo_register_test_target(EditorEyedropperControllerTest ui)

# Tone Curve TC4 (issue #889): view transform, layer geometry, hit test, input routing, and
# painting of the reusable plot pane.
# The test has its own main: the painting tests need the native platform plugin (the offscreen
# plugin gives the software scene graph). They never show a window.
add_executable(EditorPlotPaneTest
    ${ALCEDO_TEST_ROOT}/ui/editor_plot_pane_test.cpp
)
target_include_directories(EditorPlotPaneTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(EditorPlotPaneTest
    PRIVATE
        EditorPlotPane
        # BuildScopeHistogramRenderData gives the histogram layer its display heights.
        EditScope
        GTest::gtest
        Qt6::Core
        Qt6::Gui
        Qt6::Quick
        Qt6::Test
)
alcedo_ui_gtest_discover_tests(EditorPlotPaneTest
    TEST_PREFIX "EditorPlotPaneTest."
    PROPERTIES LABELS "workspace_qml;editor_tone_curve")
alcedo_register_test_target(EditorPlotPaneTest ui)

# Histogram plot painting: additive channel overlap, clip markers, and the break across a cut peak.
add_executable(EditorScopeItemPaintTest
    ${ALCEDO_TEST_ROOT}/ui/editor_scope_item_paint_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(EditorScopeItemPaintTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(EditorScopeItemPaintTest
    PRIVATE
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
        Qt6::Gui
        Qt6::Quick
        Qt6::Widgets
)
alcedo_ui_gtest_discover_tests(EditorScopeItemPaintTest
    TEST_PREFIX "EditorScopeItemPaintTest."
    PROPERTIES LABELS "workspace_qml;editor_scope")
alcedo_register_test_target(EditorScopeItemPaintTest ui)

# Phase 6C-7: an already-restored snapshot must populate the QML Tone panel
# during its first editor binding, without emitting a new adjustment patch.
add_executable(EditorAdjustmentSnapshotQmlTest
    ${ALCEDO_TEST_ROOT}/ui/editor_adjustment_snapshot_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(EditorAdjustmentSnapshotQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(EditorAdjustmentSnapshotQmlTest
    PRIVATE
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(EditorAdjustmentSnapshotQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_ui_gtest_discover_tests(EditorAdjustmentSnapshotQmlTest
    TEST_PREFIX "EditorAdjustmentSnapshotQmlTest.")
alcedo_register_test_target(EditorAdjustmentSnapshotQmlTest ui)

add_executable(EditorAdjustmentHeaderQmlTest
    ${ALCEDO_TEST_ROOT}/ui/editor_adjustment_header_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(EditorAdjustmentHeaderQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(EditorAdjustmentHeaderQmlTest
    PRIVATE
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(EditorAdjustmentHeaderQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
set_target_properties(EditorAdjustmentHeaderQmlTest PROPERTIES AUTOMOC ON)
alcedo_ui_gtest_discover_tests(EditorAdjustmentHeaderQmlTest
    TEST_PREFIX "EditorAdjustmentHeaderQmlTest."
    PROPERTIES LABELS "workspace_qml;adjustment_header")
alcedo_register_test_target(EditorAdjustmentHeaderQmlTest ui)

# SDR conversion and placement of rendered images (browser previews and render.preview), and
# the production comparison view and panel QML.
add_executable(ComparisonPresentationImageTest
    ${ALCEDO_TEST_ROOT}/ui/comparison_presentation_image_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(ComparisonPresentationImageTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(ComparisonPresentationImageTest
    PRIVATE
        AlbumBackendLib
        lcms2::lcms2
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(ComparisonPresentationImageTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
set_target_properties(ComparisonPresentationImageTest PROPERTIES AUTOMOC ON)
alcedo_ui_gtest_discover_tests(ComparisonPresentationImageTest
    TEST_PREFIX "ComparisonPresentationImageTest."
    PROPERTIES LABELS "editor_comparison")
alcedo_register_test_target(ComparisonPresentationImageTest ui)

add_executable(EditorComparisonControllerTest
    ${ALCEDO_TEST_ROOT}/ui/editor_comparison_controller_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(EditorComparisonControllerTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(EditorComparisonControllerTest
    PRIVATE
        AlbumBackendLib
        lcms2::lcms2
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(EditorComparisonControllerTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
set_target_properties(EditorComparisonControllerTest PROPERTIES AUTOMOC ON)
alcedo_ui_gtest_discover_tests(EditorComparisonControllerTest
    TEST_PREFIX "EditorComparisonControllerTest."
    PROPERTIES LABELS "editor_session;editor_comparison")
alcedo_register_test_target(EditorComparisonControllerTest ui)

# The Luminance Range and Hue Range bars of EditorMaskCreationAdapter (Mask ranges MR4) through
# the production EditorSessionController and session facade over the real history port.
add_executable(EditorMaskRangeAdapterTest
    ${ALCEDO_TEST_ROOT}/ui/editor_mask_range_adapter_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(EditorMaskRangeAdapterTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR} ${ALCEDO_TEST_ROOT}/edit/graph
)
target_link_libraries(EditorMaskRangeAdapterTest
    PRIVATE
        AlbumBackendLib
        EditorSessionService
        EditorMaskCoveragePreview
        AiMaskEditSession
        EditMaskCore
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
set_target_properties(EditorMaskRangeAdapterTest PROPERTIES AUTOMOC ON)
alcedo_ui_gtest_discover_tests(EditorMaskRangeAdapterTest
    TEST_PREFIX "EditorMaskRangeAdapterTest."
    PROPERTIES LABELS "editor_session;mask_ranges")
alcedo_register_test_target(EditorMaskRangeAdapterTest ui)

# AI Models plan, AM5: the AI Mask tool reads the installed AI Mask model set before it starts
# the sidecar, through the production EditorSessionController and session facade.
add_executable(EditorAiMaskModelSetTest
    ${ALCEDO_TEST_ROOT}/ui/editor_ai_mask_model_set_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(EditorAiMaskModelSetTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR} ${ALCEDO_TEST_ROOT}/edit/graph
)
target_link_libraries(EditorAiMaskModelSetTest
    PRIVATE
        AlbumBackendLib
        EditorSessionService
        EditorMaskCoveragePreview
        AiMaskEditSession
        EditMaskCore
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
set_target_properties(EditorAiMaskModelSetTest PROPERTIES AUTOMOC ON)
alcedo_ui_gtest_discover_tests(EditorAiMaskModelSetTest
    TEST_PREFIX "EditorAiMaskModelSetTest."
    PROPERTIES LABELS "editor_session;ai_mask")
alcedo_register_test_target(EditorAiMaskModelSetTest ui)

add_executable(EditorComparisonViewQmlTest
    ${ALCEDO_TEST_ROOT}/ui/editor_comparison_view_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(EditorComparisonViewQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(EditorComparisonViewQmlTest
    PRIVATE
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(EditorComparisonViewQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
set_target_properties(EditorComparisonViewQmlTest PROPERTIES AUTOMOC ON)
alcedo_ui_gtest_discover_tests(EditorComparisonViewQmlTest
    TEST_PREFIX "EditorComparisonViewQmlTest."
    PROPERTIES LABELS "workspace_qml;editor_comparison")
alcedo_register_test_target(EditorComparisonViewQmlTest ui)

# Display Transform QML snapshot: verifies ODT params populate the
# Display Transform panel on first bind and method/space/EOTF changes.
add_executable(EditorDisplayTransformSnapshotQmlTest
    ${ALCEDO_TEST_ROOT}/ui/editor_display_transform_snapshot_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(EditorDisplayTransformSnapshotQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(EditorDisplayTransformSnapshotQmlTest
    PRIVATE
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(EditorDisplayTransformSnapshotQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_ui_gtest_discover_tests(EditorDisplayTransformSnapshotQmlTest
    TEST_PREFIX "EditorDisplayTransformSnapshotQmlTest.")
alcedo_register_test_target(EditorDisplayTransformSnapshotQmlTest ui)

# Phase 6F: shared crop equations and QML-facing lens catalog adapter.
add_executable(EditorGeometryMathTest
    ${ALCEDO_TEST_ROOT}/ui/editor_geometry_math_test.cpp
)
target_include_directories(EditorGeometryMathTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(EditorGeometryMathTest
  PRIVATE
    AlcedoInProcessTestMain
    AlbumBackendLib
    GTest::gtest
    JSON
    Qt6::Core
    Qt6::Gui
    Qt6::Qml
    Qt6::Quick
    Qt6::Test
    Qt6::Widgets
)
alcedo_ui_gtest_discover_tests(EditorGeometryMathTest TEST_PREFIX "EditorGeometryMathTest.")
alcedo_register_test_target(EditorGeometryMathTest ui)

# Phase 6F: Geometry panel snapshot, overlay synchronization, and patch shape.
add_executable(EditorGeometryPanelQmlTest
    ${ALCEDO_TEST_ROOT}/ui/editor_geometry_panel_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(EditorGeometryPanelQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(EditorGeometryPanelQmlTest
    PRIVATE
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(EditorGeometryPanelQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_ui_gtest_discover_tests(EditorGeometryPanelQmlTest
    TEST_PREFIX "EditorGeometryPanelQmlTest."
    PROPERTIES LABELS "workspace_qml;geometry_panel")
alcedo_register_test_target(EditorGeometryPanelQmlTest ui)

# Phase 6G: RAW Decode capability checks, user input, complete operator params,
# and session snapshot replay through the production QML panel.
add_executable(EditorRawDecodePanelQmlTest
    ${ALCEDO_TEST_ROOT}/ui/editor_raw_decode_panel_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(EditorRawDecodePanelQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR} ${ALCEDO_TEST_ROOT}
)
target_link_libraries(EditorRawDecodePanelQmlTest
    PRIVATE
        AlbumBackendLib
        CameraProfileLibraryService
        DcpCameraProfileBinding
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(EditorRawDecodePanelQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_ui_gtest_discover_tests(EditorRawDecodePanelQmlTest
    TEST_PREFIX "EditorRawDecodePanelQmlTest."
    PROPERTIES LABELS "workspace_qml;raw_decode_panel")
alcedo_register_test_target(EditorRawDecodePanelQmlTest ui)

# SM3.E (#537): the training data notice of the Sky model in the production AI Mask panel.
add_executable(RangeSelectorBarQmlTest
    ${ALCEDO_TEST_ROOT}/ui/range_selector_bar_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(RangeSelectorBarQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(RangeSelectorBarQmlTest
    PRIVATE
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::Widgets
)
target_compile_definitions(RangeSelectorBarQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_ui_gtest_discover_tests(RangeSelectorBarQmlTest
    TEST_PREFIX "RangeSelectorBarQmlTest."
    PROPERTIES LABELS "workspace_qml;mask")
alcedo_register_test_target(RangeSelectorBarQmlTest ui)

add_executable(EditorMasksPanelQmlTest
    ${ALCEDO_TEST_ROOT}/ui/editor_masks_panel_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(EditorMasksPanelQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(EditorMasksPanelQmlTest
    PRIVATE
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(EditorMasksPanelQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_ui_gtest_discover_tests(EditorMasksPanelQmlTest
    TEST_PREFIX "EditorMasksPanelQmlTest."
    PROPERTIES LABELS "workspace_qml;mask")
alcedo_register_test_target(EditorMasksPanelQmlTest ui)

add_executable(EditorAiMaskPanelQmlTest
    ${ALCEDO_TEST_ROOT}/ui/editor_ai_mask_panel_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(EditorAiMaskPanelQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(EditorAiMaskPanelQmlTest
    PRIVATE
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(EditorAiMaskPanelQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_ui_gtest_discover_tests(EditorAiMaskPanelQmlTest
    TEST_PREFIX "EditorAiMaskPanelQmlTest."
    PROPERTIES LABELS "workspace_qml;ai_mask")
alcedo_register_test_target(EditorAiMaskPanelQmlTest ui)

add_executable(MaskEditGeometryTest
    ${ALCEDO_TEST_ROOT}/ui/mask_edit_geometry_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/ai_mask_prompt_geometry_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/ai_mask_input_overlay_geometry_test.cpp
)
target_include_directories(MaskEditGeometryTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
)
target_link_libraries(MaskEditGeometryTest
    PRIVATE
        AlcedoInProcessTestMain
        EditorRhiViewport
        EditGeometry
        GTest::gtest
        Qt6::Core
        Qt6::Gui
        Qt6::Test
)
alcedo_ui_gtest_discover_tests(MaskEditGeometryTest
    TEST_PREFIX "MaskEditGeometryTest."
    PROPERTIES LABELS "mask_edit;interaction")
alcedo_register_test_target(MaskEditGeometryTest ui)

add_executable(MaskOverlayControlTest
    ${ALCEDO_TEST_ROOT}/ui/mask_overlay_control_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(MaskOverlayControlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(MaskOverlayControlTest
    PRIVATE
        EditorRhiViewport
        AppTheme
        EditGeometry
        GTest::gtest
        Qt6::Core
        Qt6::Gui
        Qt6::Test
        Qt6::Quick
        Qt6::Widgets
)
alcedo_ui_gtest_discover_tests(MaskOverlayControlTest
    TEST_PREFIX "MaskOverlayControlTest."
    PROPERTIES LABELS "mask_overlay;editor_rhi")
alcedo_register_test_target(MaskOverlayControlTest ui)

# Crop and Mask overlay cursors: shared axis mapping, rotate bitmap, and the
# overlay item showing the Crop rotate marker.
add_executable(OverlayCursorTest
    ${ALCEDO_TEST_ROOT}/ui/overlay_cursor_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(OverlayCursorTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(OverlayCursorTest
    PRIVATE
        EditorRhiViewport
        GTest::gtest
        Qt6::Core
        Qt6::Gui
        Qt6::Test
        Qt6::Quick
        Qt6::Widgets
)
alcedo_ui_gtest_discover_tests(OverlayCursorTest
    TEST_PREFIX "OverlayCursorTest."
    PROPERTIES LABELS "mask_overlay;editor_rhi")
alcedo_register_test_target(OverlayCursorTest ui)

# Geometry crop frame (#221): presented-frame mapping, source size, frame-space
# edits under the rotated preview, rotated-source constraint, and fit view lock.
add_executable(EditorCropInteractionTest
    ${ALCEDO_TEST_ROOT}/ui/editor_crop_interaction_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(EditorCropInteractionTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(EditorCropInteractionTest
    PRIVATE
        EditorRhiViewport
        EditGeometry
        GTest::gtest
        Qt6::Core
        Qt6::Gui
        Qt6::Test
        Qt6::Quick
        Qt6::Widgets
)
alcedo_ui_gtest_discover_tests(EditorCropInteractionTest
    TEST_PREFIX "EditorCropInteractionTest."
    PROPERTIES LABELS "geometry_overlay;interaction")
alcedo_register_test_target(EditorCropInteractionTest ui)

# Editor viewport pointer input (#708): mouse wheel zoom with and without Ctrl,
# trackpad pan, pinch, true zoom, and overlay geometry at several DPRs.
add_executable(EditorOverlayInteractionTest
    ${ALCEDO_TEST_ROOT}/ui/editor_overlay_interaction_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(EditorOverlayInteractionTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(EditorOverlayInteractionTest
    PRIVATE
        EditorRhiViewport
        EditorViewerLogic
        GTest::gtest
        Qt6::Core
        Qt6::Gui
        Qt6::Test
        Qt6::Quick
        Qt6::Qml
        Qt6::Widgets
)
alcedo_ui_gtest_discover_tests(EditorOverlayInteractionTest
    TEST_PREFIX "EditorOverlayInteractionTest."
    PROPERTIES LABELS "editor_rhi;interaction")
alcedo_register_test_target(EditorOverlayInteractionTest ui)

# The write slot of the next editor frame: an image that no display frame reads (#1267).
add_executable(DirectPresentSlotSelectionTest
    ${ALCEDO_TEST_ROOT}/ui/direct_present_slot_selection_test.cpp
)
target_include_directories(DirectPresentSlotSelectionTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(DirectPresentSlotSelectionTest
    PRIVATE
        EditorRhiViewport
        GTest::gtest_main
)
alcedo_ui_gtest_discover_tests(DirectPresentSlotSelectionTest
    TEST_PREFIX "DirectPresentSlotSelectionTest."
    PROPERTIES LABELS "editor_rhi;presentation")
alcedo_register_test_target(DirectPresentSlotSelectionTest ui)

# Minimized editor window: the viewport sink refuses frames at once instead of
# waiting for a scene-graph consumer, and the target is writable after restore.
add_executable(EditorViewportSuspensionTest
    ${ALCEDO_TEST_ROOT}/ui/editor_viewport_suspension_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(EditorViewportSuspensionTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(EditorViewportSuspensionTest
    PRIVATE
        EditorRhiViewport
        GTest::gtest
        Qt6::Core
        Qt6::Gui
        Qt6::Test
        Qt6::Quick
        Qt6::Widgets
)
alcedo_ui_gtest_discover_tests(EditorViewportSuspensionTest
    TEST_PREFIX "EditorViewportSuspensionTest."
    PROPERTIES LABELS "editor_rhi;presentation")
alcedo_register_test_target(EditorViewportSuspensionTest ui)

# #1326 step 2: the photo slot regions of the viewport, and the frames, sessions, geometry, and
# render region of each photo slot through its own sink and queue.
add_executable(ViewportPhotoSlotsTest
    ${ALCEDO_TEST_ROOT}/ui/viewport_photo_slots_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(ViewportPhotoSlotsTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(ViewportPhotoSlotsTest
    PRIVATE
        EditorRhiViewport
        GTest::gtest
        Qt6::Core
        Qt6::Gui
        Qt6::Test
        Qt6::Quick
        Qt6::Widgets
)
alcedo_ui_gtest_discover_tests(ViewportPhotoSlotsTest
    TEST_PREFIX "ViewportPhotoSlotsTest."
    PROPERTIES LABELS "editor_rhi;presentation")
alcedo_register_test_target(ViewportPhotoSlotsTest ui)

# SM8.5: the coverage presentation channel with real native targets, a real QRhi, and a real
# render device of the Vulkan editor (#1408).
add_executable(MaskCoveragePresentationTest
    ${ALCEDO_TEST_ROOT}/ui/mask_coverage_presentation_test.cpp
)
target_include_directories(MaskCoveragePresentationTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
# EditScope: the support header wraps the sink in a FinalDisplayFrameTapSink.
target_link_libraries(MaskCoveragePresentationTest
    PRIVATE
        EditorRhiViewport
        EditInput
        EditScope
        GTest::gtest
        Qt6::Core
        Qt6::Gui
        Qt6::GuiPrivate
        Qt6::OpenGL
)
if(WIN32)
    # editor_startup.hpp includes Windows.h; keep winsock.h out so winsock2.h users compile.
    target_compile_definitions(MaskCoveragePresentationTest PRIVATE WIN32_LEAN_AND_MEAN)
endif()
if(ALCEDO_VULKAN_EDITOR_ENABLED)
    # Phase VK18 of #1036: the Vulkan pipeline device writes, Qt Quick Vulkan samples on the
    # display device (Windows); on macOS (phase VK24) Qt Quick Metal samples the images as
    # Metal textures.
    target_link_libraries(MaskCoveragePresentationTest PRIVATE EditRuntimeVulkanPasses)
    add_dependencies(MaskCoveragePresentationTest AlcedoVulkanKernels)
    alcedo_ui_gtest_discover_tests(MaskCoveragePresentationTest
        TEST_PREFIX "MaskCoveragePresentationTest.Vulkan."
        TEST_LIST MaskCoveragePresentationVulkanTests
        PROPERTIES LABELS "editor_rhi;presentation;mask;gpu;vulkan")
endif()
alcedo_register_test_target(MaskCoveragePresentationTest ui)

# Windows display ICC plan W1: the display table and the 8-bit image conversion with LittleCMS.
add_executable(DisplayColorTransformTest
    ${ALCEDO_TEST_ROOT}/ui/display_color_transform_test.cpp
)
target_include_directories(DisplayColorTransformTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(DisplayColorTransformTest
    PRIVATE DisplayColorTransform lcms2::lcms2 GTest::gtest_main Qt6::Gui)
alcedo_ui_gtest_discover_tests(DisplayColorTransformTest
    TEST_PREFIX "DisplayColorTransformTest."
    PROPERTIES LABELS "editor_rhi;display_output")
alcedo_register_test_target(DisplayColorTransformTest ui)

# W2: the destination rules, the monitor state change detection, and the window object on the Qt
# offscreen platform.
add_executable(WindowDisplayDestinationTest
    ${ALCEDO_TEST_ROOT}/ui/window_display_destination_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(WindowDisplayDestinationTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(WindowDisplayDestinationTest
    PRIVATE
        WindowDisplayDestination
        lcms2::lcms2
        GTest::gtest
        Qt6::Core
        Qt6::Gui
        Qt6::Test
        Qt6::Widgets
)
alcedo_ui_gtest_discover_tests(WindowDisplayDestinationTest
    TEST_PREFIX "WindowDisplayDestinationTest."
    PROPERTIES LABELS "editor_rhi;display_output")
alcedo_register_test_target(WindowDisplayDestinationTest ui)

# W2: the Windows color system query on the monitors of the test machine.
if(WIN32)
    add_executable(MonitorColorProfileTest
        ${ALCEDO_TEST_ROOT}/ui/monitor_color_profile_test.cpp
    )
    target_include_directories(MonitorColorProfileTest PUBLIC ${ALCEDO_INCLUDE_DIR})
    target_link_libraries(MonitorColorProfileTest
        PRIVATE WindowDisplayDestination GTest::gtest_main user32)
    alcedo_ui_gtest_discover_tests(MonitorColorProfileTest
        TEST_PREFIX "MonitorColorProfileTest."
        PROPERTIES LABELS "editor_rhi;display_output")
    alcedo_register_test_target(MonitorColorProfileTest ui)

    # W4: the Display profile tile of Settings > LUTs and Color Management (a Windows-only tile)
    # with monitor states given to the window destination of the tile.
    add_executable(DisplayProfileTileQmlTest
        ${ALCEDO_TEST_ROOT}/ui/display_profile_tile_qml_test.cpp
        ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
    )
    target_include_directories(DisplayProfileTileQmlTest
        PUBLIC ${ALCEDO_INCLUDE_DIR}
        PRIVATE ${ALCEDO_TEST_DIR}
    )
    target_link_libraries(DisplayProfileTileQmlTest
        PRIVATE
            DisplayProfileReadout
            AppTheme
            ColorEncodingCatalog
            lcms2::lcms2
            GTest::gtest
            Qt6::Core
            Qt6::Gui
            Qt6::Test
            Qt6::Qml
            Qt6::Quick
            Qt6::QuickControls2
            Qt6::Widgets
    )
    target_compile_definitions(DisplayProfileTileQmlTest
        PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
    )
    alcedo_ui_gtest_discover_tests(DisplayProfileTileQmlTest
        TEST_PREFIX "DisplayProfileTileQmlTest."
        PROPERTIES LABELS "workspace_qml;display_output")
    alcedo_register_test_target(DisplayProfileTileQmlTest ui)
endif()

# SM8.6: the one viewport composite of the photo and the Mask coverage, on the real QRhi and coverage
# channel of each backend (one process per backend, as MaskCoveragePresentationTest).
add_executable(ViewportCoverageCompositeTest
    ${ALCEDO_TEST_ROOT}/ui/viewport_coverage_composite_test.cpp
)
target_include_directories(ViewportCoverageCompositeTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(ViewportCoverageCompositeTest
    PRIVATE
        EditorRhiViewport
        EditorMaskCoveragePreview
        EditInput
        EditScope
        GTest::gtest
        Qt6::Core
        Qt6::Gui
        Qt6::GuiPrivate
        Qt6::OpenGL
)
if(WIN32)
    target_compile_definitions(ViewportCoverageCompositeTest PRIVATE WIN32_LEAN_AND_MEAN)
endif()
if(ALCEDO_VULKAN_EDITOR_ENABLED)
    # Phase VK18 of #1036: the Vulkan pipeline device writes, Qt Quick Vulkan samples on the
    # display device (Windows); on macOS (phase VK24) Qt Quick Metal samples the images as
    # Metal textures.
    target_link_libraries(ViewportCoverageCompositeTest PRIVATE EditRuntimeVulkanPasses)
    add_dependencies(ViewportCoverageCompositeTest AlcedoVulkanKernels)
    alcedo_ui_gtest_discover_tests(ViewportCoverageCompositeTest
        TEST_PREFIX "ViewportCoverageCompositeTest.Vulkan."
        TEST_LIST ViewportCoverageCompositeVulkanTests
        PROPERTIES LABELS "editor_rhi;presentation;mask;gpu;vulkan")
endif()
alcedo_register_test_target(ViewportCoverageCompositeTest ui)

# Mask ranges MR3: the coverage of one probed Mask from the photo render, in the viewport coverage
# channel of each backend (one process per backend, as MaskCoveragePresentationTest).
add_executable(MaskRangeCoverageProbeTest
    ${ALCEDO_TEST_ROOT}/ui/mask_range_coverage_probe_test.cpp
)
target_include_directories(MaskRangeCoverageProbeTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(MaskRangeCoverageProbeTest
    PRIVATE
        EditorRhiViewport
        EditInput
        GTest::gtest
        Qt6::Core
        Qt6::Gui
        Qt6::GuiPrivate
        Qt6::OpenGL
)
if(WIN32)
    target_compile_definitions(MaskRangeCoverageProbeTest PRIVATE WIN32_LEAN_AND_MEAN)
endif()
if(ALCEDO_VULKAN_EDITOR_ENABLED)
    # Phase VK18 of #1036: the Vulkan pipeline device writes, Qt Quick Vulkan samples on the
    # display device (Windows); on macOS (phase VK24) Qt Quick Metal samples the images as
    # Metal textures.
    target_link_libraries(MaskRangeCoverageProbeTest PRIVATE EditRuntimeVulkanPasses)
    add_dependencies(MaskRangeCoverageProbeTest AlcedoVulkanKernels)
    alcedo_ui_gtest_discover_tests(MaskRangeCoverageProbeTest
        TEST_PREFIX "MaskRangeCoverageProbeTest.Vulkan."
        TEST_LIST MaskRangeCoverageProbeVulkanTests
        PROPERTIES LABELS "editor_rhi;presentation;mask;gpu;vulkan")
endif()
alcedo_register_test_target(MaskRangeCoverageProbeTest ui)

add_executable(AnalyticMaskCreationTest
    ${ALCEDO_TEST_ROOT}/ui/analytic_mask_creation_test.cpp
)
target_include_directories(AnalyticMaskCreationTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR} ${ALCEDO_TEST_ROOT}/edit/graph
)
target_link_libraries(AnalyticMaskCreationTest
    PRIVATE
        AlcedoInProcessTestMain
        EditorMaskCreationController
        EditorViewerLogic
        EditGraph
        GTest::gtest
        Qt6::Core
        Qt6::Gui
        Qt6::Test
)
alcedo_ui_gtest_discover_tests(AnalyticMaskCreationTest
    TEST_PREFIX "AnalyticMaskCreationTest."
    PROPERTIES LABELS "mask_creation;interaction")
alcedo_register_test_target(AnalyticMaskCreationTest ui)

# Real-project regression: replay production Main.qml Copy/Paste and verify
# that a reopened target publishes the saved Tone values to its QML models.
add_executable(EditorAdjustmentTransferRealProjectE2eTest
    ${ALCEDO_TEST_ROOT}/ui/editor_adjustment_transfer_real_project_e2e_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/main_qml_test_fixture.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(EditorAdjustmentTransferRealProjectE2eTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(EditorAdjustmentTransferRealProjectE2eTest
    PRIVATE
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(EditorAdjustmentTransferRealProjectE2eTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_ui_gtest_discover_tests(EditorAdjustmentTransferRealProjectE2eTest
    TEST_PREFIX "EditorAdjustmentTransferRealProjectE2eTest."
    PROPERTIES LABELS "workspace_qml;real_project")
alcedo_register_test_target(EditorAdjustmentTransferRealProjectE2eTest ui)
alcedo_link_quickqanava_qml(EditorAdjustmentTransferRealProjectE2eTest)

# Phase 1D: extracted editor action components. Each target loads one QML
# component from source with only explicit fake collaborators.
add_executable(EditorWorkspaceNavigationQmlTest
    ${ALCEDO_TEST_ROOT}/ui/editor_workspace_navigation_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(EditorWorkspaceNavigationQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(EditorWorkspaceNavigationQmlTest
    PRIVATE
        AppTheme
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(EditorWorkspaceNavigationQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_ui_gtest_discover_tests(EditorWorkspaceNavigationQmlTest
    TEST_PREFIX "EditorWorkspaceNavigationQmlTest."
    PROPERTIES LABELS "workspace_qml"
)
alcedo_register_test_target(EditorWorkspaceNavigationQmlTest ui)

add_executable(EditorAdjustmentTransferActionsQmlTest
    ${ALCEDO_TEST_ROOT}/ui/editor_adjustment_transfer_actions_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(EditorAdjustmentTransferActionsQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(EditorAdjustmentTransferActionsQmlTest
    PRIVATE
        AppTheme
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(EditorAdjustmentTransferActionsQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_ui_gtest_discover_tests(EditorAdjustmentTransferActionsQmlTest
    TEST_PREFIX "EditorAdjustmentTransferActionsQmlTest."
    PROPERTIES LABELS "workspace_qml"
)
alcedo_register_test_target(EditorAdjustmentTransferActionsQmlTest ui)

# Transfer dialog: verifies the real AdjustmentTransferDialog three-pane copy
# surface and the read-only paste node/item summary, without a merge strategy
# switcher or merge accept label.
add_executable(AdjustmentTransferDialogQmlTest
    ${ALCEDO_TEST_ROOT}/ui/editor_adjustment_transfer_dialog_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(AdjustmentTransferDialogQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(AdjustmentTransferDialogQmlTest
    PRIVATE
        AlbumBackendLib
        AppTheme
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(AdjustmentTransferDialogQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
    PRIVATE ALCEDO_ZH_CN_QM_FILE="${CMAKE_BINARY_DIR}/alcedo_studio/src/alcedo_main_zh_CN.qm"
)
add_dependencies(AdjustmentTransferDialogQmlTest alcedo_main_lrelease)
alcedo_ui_gtest_discover_tests(AdjustmentTransferDialogQmlTest
    TEST_PREFIX "AdjustmentTransferDialogQmlTest."
    PROPERTIES LABELS "workspace_qml"
)
alcedo_register_test_target(AdjustmentTransferDialogQmlTest ui)

# Phase 6B: tone-curve model (pointer-drag behavior + operator params JSON).
add_executable(EditorToneCurveModelTest
    ${ALCEDO_TEST_ROOT}/ui/editor_tone_curve_model_test.cpp
)
target_include_directories(EditorToneCurveModelTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(EditorToneCurveModelTest
  PRIVATE
    AlcedoInProcessTestMain
    AlbumBackendLib
    GTest::gtest
    JSON
    Qt6::Core
    Qt6::Gui
    Qt6::Qml
    Qt6::Quick
    Qt6::Test
    Qt6::Widgets
)
alcedo_ui_gtest_discover_tests(EditorToneCurveModelTest TEST_PREFIX "EditorToneCurveModelTest.")
alcedo_register_test_target(EditorToneCurveModelTest ui)

# Phase 6D: Look panel typed models (WB / HSL / CDL / LUT) — no QML/GPU.
add_executable(EditorLookModelTest
    ${ALCEDO_TEST_ROOT}/ui/editor_look_model_test.cpp
)
target_include_directories(EditorLookModelTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(EditorLookModelTest
  PRIVATE
    AlcedoInProcessTestMain
    AlbumBackendLib
    GTest::gtest
    JSON
    Qt6::Core
    Qt6::Gui
    Qt6::Qml
    Qt6::Quick
    Qt6::Test
    Qt6::Widgets
)
alcedo_ui_gtest_discover_tests(EditorLookModelTest TEST_PREFIX "EditorLookModelTest.")
alcedo_register_test_target(EditorLookModelTest ui)

# LUT browser queries, Color Grade target binding (LUT library plan L5), and LUT previews (#598).
add_executable(LutLibraryModelTest
    ${ALCEDO_TEST_ROOT}/ui/lut_library_model_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/lut_library_controller_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/lut_remembered_encodings_controller_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/lut_preview_controller_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(LutLibraryModelTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(LutLibraryModelTest
  PRIVATE
    AlbumBackendLib
    lcms2::lcms2
    EditRuntime
    GTest::gtest
    JSON
    Qt6::Core
    Qt6::Gui
    Qt6::Qml
    Qt6::Quick
    Qt6::Test
    Qt6::Widgets
)
if(WIN32)
  target_link_libraries(LutLibraryModelTest PRIVATE psapi)
endif()
alcedo_ui_gtest_discover_tests(LutLibraryModelTest TEST_PREFIX "LutLibraryModelTest.")
alcedo_register_test_target(LutLibraryModelTest ui)

# Phase 6D: pure CDL trackball disc geometry (no QQuickWindow / GPU).
add_executable(EditorCdlTrackballGeometryTest
    ${ALCEDO_TEST_ROOT}/ui/editor_cdl_trackball_geometry_test.cpp
)
target_include_directories(EditorCdlTrackballGeometryTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(EditorCdlTrackballGeometryTest
  PRIVATE
    AlcedoInProcessTestMain
    AlbumBackendLib
    GTest::gtest
    JSON
    Qt6::Core
    Qt6::Gui
    Qt6::Qml
    Qt6::Quick
    Qt6::Test
    Qt6::Widgets
)
alcedo_ui_gtest_discover_tests(EditorCdlTrackballGeometryTest TEST_PREFIX "EditorCdlTrackballGeometryTest.")
alcedo_register_test_target(EditorCdlTrackballGeometryTest ui)

# Library date activity graph: rolling year from latest photo, leap-year cells,
# histogram cache across a date filter, and calendar/activity style switch.
add_executable(DateCommitGraphQmlTest
    ${ALCEDO_TEST_ROOT}/ui/date_commit_graph_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
    ${ALCEDO_SRC_DIR}/ui/alcedo_main/app_theme.cpp
    ${ALCEDO_SRC_DIR}/include/ui/alcedo_main/app_theme.hpp
    ${ALCEDO_SRC_DIR}/config/resource.qrc
)
target_include_directories(DateCommitGraphQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(DateCommitGraphQmlTest
    PRIVATE
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(DateCommitGraphQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
set_target_properties(DateCommitGraphQmlTest PROPERTIES AUTOMOC ON)
alcedo_ui_gtest_discover_tests(DateCommitGraphQmlTest
    TEST_PREFIX "DateCommitGraphQmlTest."
    PROPERTIES LABELS "workspace_qml;date_filter"
)
alcedo_register_test_target(DateCommitGraphQmlTest ui)

# Collections sidebar tree (expand/collapse, inline create and rename, drag to move, keys) and
# the image-menu "Add to" sub-menu (issue #732), over a C++ fake folder controller.
add_executable(CollectionsPanelQmlTest
    ${ALCEDO_TEST_ROOT}/ui/collections_panel_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
    ${ALCEDO_SRC_DIR}/ui/alcedo_main/app_theme.cpp
    ${ALCEDO_SRC_DIR}/include/ui/alcedo_main/app_theme.hpp
    ${ALCEDO_SRC_DIR}/config/resource.qrc
)
target_include_directories(CollectionsPanelQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(CollectionsPanelQmlTest
    PRIVATE
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(CollectionsPanelQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
set_target_properties(CollectionsPanelQmlTest PROPERTIES AUTOMOC ON)
alcedo_ui_gtest_discover_tests(CollectionsPanelQmlTest
    TEST_PREFIX "CollectionsPanelQmlTest."
    PROPERTIES LABELS "workspace_qml;collections"
)
alcedo_register_test_target(CollectionsPanelQmlTest ui)

# LUT browser rail page QML (LUT library plan L6A): tiles, full titles, filter rows, and tile
# application over the real LUT library model and target controller.
add_executable(EditorLutBrowserPanelQmlTest
    ${ALCEDO_TEST_ROOT}/ui/editor_lut_browser_panel_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(EditorLutBrowserPanelQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(EditorLutBrowserPanelQmlTest
    PRIVATE
        AlbumBackendLib
        AppTheme
        GTest::gtest
        JSON
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(EditorLutBrowserPanelQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
set_target_properties(EditorLutBrowserPanelQmlTest PROPERTIES AUTOMOC ON)
alcedo_ui_gtest_discover_tests(EditorLutBrowserPanelQmlTest
    TEST_PREFIX "EditorLutBrowserPanelQmlTest."
    PROPERTIES LABELS "workspace_qml;lut_panel"
)
alcedo_register_test_target(EditorLutBrowserPanelQmlTest ui)

# Export naming editor: pattern validity, ordered-field preview, and QML loading.
add_executable(ExportNamingEditorQmlTest
    ${ALCEDO_TEST_ROOT}/ui/export_naming_editor_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(ExportNamingEditorQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(ExportNamingEditorQmlTest
    PRIVATE
        AlbumBackendLib
        AppTheme
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::Widgets
)
target_compile_definitions(ExportNamingEditorQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
set_target_properties(ExportNamingEditorQmlTest PROPERTIES AUTOMOC ON)
alcedo_ui_gtest_discover_tests(ExportNamingEditorQmlTest
    TEST_PREFIX "ExportNamingEditorQmlTest."
    PROPERTIES LABELS "workspace_qml;export_panel"
)
alcedo_register_test_target(ExportNamingEditorQmlTest ui)

# Export presets: matching preset, applying a preset, and user presets in QML.
add_executable(ExportPresetPickerQmlTest
    ${ALCEDO_TEST_ROOT}/ui/export_preset_picker_qml_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(ExportPresetPickerQmlTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(ExportPresetPickerQmlTest
    PRIVATE
        AlbumBackendLib
        AppTheme
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::Widgets
)
target_compile_definitions(ExportPresetPickerQmlTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
set_target_properties(ExportPresetPickerQmlTest PROPERTIES AUTOMOC ON)
alcedo_ui_gtest_discover_tests(ExportPresetPickerQmlTest
    TEST_PREFIX "ExportPresetPickerQmlTest."
    PROPERTIES LABELS "workspace_qml;export_panel"
)
alcedo_register_test_target(ExportPresetPickerQmlTest ui)

# Phase 6D Look panel interaction reproduction (layout, drag, double-click, flick).
add_executable(EditorLookPanelInteractionTest
    ${ALCEDO_TEST_ROOT}/ui/editor_look_panel_interaction_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(EditorLookPanelInteractionTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(EditorLookPanelInteractionTest
    PRIVATE
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(EditorLookPanelInteractionTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_ui_gtest_discover_tests(EditorLookPanelInteractionTest
    TEST_PREFIX "EditorLookPanelInteractionTest."
    PROPERTIES LABELS "workspace_qml;look_panel"
)
alcedo_register_test_target(EditorLookPanelInteractionTest ui)

# Qt Quick Test: multi-slider user ops through production session/history path.
# QML under tests/ui/qml/tst_*.qml; C++ wires EditorSessionController + real
# EditorSessionHistoryPort + pipeline guard + contended render worker.
add_executable(EditorMultiSliderQuickTest
    ${ALCEDO_TEST_ROOT}/ui/editor_multi_slider_quicktest.cpp
)
target_include_directories(EditorMultiSliderQuickTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(EditorMultiSliderQuickTest
    PRIVATE
        AlbumBackendLib
        EditPipeline
        PipelineHistory
        EditorAdjustmentPipeline
        Qt6::Core
        Qt6::Gui
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickTest
        Qt6::Test
        Qt6::Widgets
)
# QUICK_TEST_SOURCE_DIR → directory containing tst_*.qml
target_compile_definitions(EditorMultiSliderQuickTest
    PRIVATE
        ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
        QUICK_TEST_SOURCE_DIR="${ALCEDO_TEST_ROOT}/ui/qml"
)
# Quick Test discovers tests at runtime from QML; register one ctest entry.
add_test(NAME EditorMultiSliderQuickTest
    COMMAND EditorMultiSliderQuickTest
    WORKING_DIRECTORY $<TARGET_FILE_DIR:EditorMultiSliderQuickTest>
)
set_tests_properties(EditorMultiSliderQuickTest PROPERTIES
    LABELS "workspace_qml;look_panel;quicktest"
    TIMEOUT 600
)
alcedo_register_test_target(EditorMultiSliderQuickTest ui)

# Qt Quick Test: lens catalog picker (collapsible two-tier searchable menu,
# normalized fuzzy matching, detection mapping) plus the RAW Decode
# auto-recognition rules against a scripted-EXIF recording session.
# QML under tests/ui/qml_lens_picker/.
add_executable(EditorLensPickerQuickTest
    ${ALCEDO_TEST_ROOT}/ui/editor_lens_picker_quicktest.cpp
    ${ALCEDO_SRC_DIR}/config/resource.qrc
)
target_include_directories(EditorLensPickerQuickTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(EditorLensPickerQuickTest
    PRIVATE
        AlbumBackendLib
        Qt6::Core
        Qt6::Gui
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::QuickTest
        Qt6::Svg
        Qt6::Test
        Qt6::Widgets
)
target_compile_definitions(EditorLensPickerQuickTest
    PRIVATE
        ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
        QUICK_TEST_SOURCE_DIR="${ALCEDO_TEST_ROOT}/ui/qml_lens_picker"
)
add_test(NAME EditorLensPickerQuickTest
    COMMAND EditorLensPickerQuickTest
    WORKING_DIRECTORY $<TARGET_FILE_DIR:EditorLensPickerQuickTest>
)
set_tests_properties(EditorLensPickerQuickTest PROPERTIES
    LABELS "workspace_qml;raw_decode_panel;quicktest"
    TIMEOUT 300
)
alcedo_register_test_target(EditorLensPickerQuickTest ui)

# Qt Quick Test: frame times of the Library on the production Main.qml of the compiled Alcedo.Main
# module, with a copy of a real project (#1545). A measurement, not a ctest test: it needs a
# project package and a release build, and scripts/library_frame_time.py runs it. QT_QML_DEBUG
# lets qmlprofiler attach to the run (scripts/library_frame_time.py --qml-profile).
add_executable(LibraryFrameTimeQuickTest
    ${ALCEDO_TEST_ROOT}/ui/library_frame_time_quicktest.cpp
    ${ALCEDO_SRC_DIR}/ui/alcedo_main/application_module_qml_types.cpp
    ${ALCEDO_SRC_DIR}/include/ui/alcedo_main/application_module_qml_types.hpp
)
target_include_directories(LibraryFrameTimeQuickTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(LibraryFrameTimeQuickTest
    PRIVATE
        AlbumBackendLib
        AlcedoMainQml
        AlcedoMainQmlplugin
        UiLocalization
        Qt6::Core
        Qt6::Gui
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickDialogs2
        Qt6::QuickEffects
        Qt6::QuickTest
        Qt6::Network
        Qt6::Svg
        Qt6::Test
        Qt6::Widgets
)
target_compile_definitions(LibraryFrameTimeQuickTest
    PRIVATE
        QT_QML_DEBUG
        QUICK_TEST_SOURCE_DIR="${ALCEDO_TEST_ROOT}/ui/qml_library_frame_time"
)
# The harness runs next to alcedo_main: there it finds the runtime DLLs, qt.conf, and the resources
# that alcedo_main installs beside itself (config/film_print, config/models, lensfun.dll), so the
# renders of the measurement are the renders of the app. The test runtime folder of this directory
# is not used (ALCEDO_WINDOWS_TEST_RUNTIME_DLLS_DONE).
set_target_properties(LibraryFrameTimeQuickTest PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:alcedo_main>"
    ALCEDO_WINDOWS_TEST_RUNTIME_DLLS_DONE TRUE
)
add_dependencies(LibraryFrameTimeQuickTest alcedo_main)
alcedo_link_quickqanava_qml(LibraryFrameTimeQuickTest)
if(COMMAND qt_finalize_target)
    qt_finalize_target(LibraryFrameTimeQuickTest)
elseif(COMMAND qt_finalize_executable)
    qt_finalize_executable(LibraryFrameTimeQuickTest)
endif()
if(COMMAND qt_import_qml_plugins)
    qt_import_qml_plugins(LibraryFrameTimeQuickTest)
endif()
alcedo_register_test_target(LibraryFrameTimeQuickTest ui)

add_executable(EditorRealRawGpuE2eTest
    ${ALCEDO_TEST_ROOT}/ui/editor_real_raw_gpu_e2e_test.cpp
)
target_include_directories(EditorRealRawGpuE2eTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(EditorRealRawGpuE2eTest
    PRIVATE
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(EditorRealRawGpuE2eTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_register_test_target(EditorRealRawGpuE2eTest ui)
alcedo_link_quickqanava_qml(EditorRealRawGpuE2eTest)

add_executable(EditorPreviewPresentTrajectoryTest
    ${ALCEDO_TEST_ROOT}/ui/editor_preview_present_trajectory_test.cpp
)
target_include_directories(EditorPreviewPresentTrajectoryTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(EditorPreviewPresentTrajectoryTest
    PRIVATE
        AlbumBackendLib
        PreviewPerformance
        GTest::gtest
        Qt6::Core
        Qt6::Gui
        Qt6::Test
        Qt6::Quick
        Qt6::Widgets
)
target_compile_definitions(EditorPreviewPresentTrajectoryTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_register_test_target(EditorPreviewPresentTrajectoryTest ui)

if(ALCEDO_VULKAN_EDITOR_ENABLED)
  # Phase VK18 of #1036: a RAW in the editor on the Vulkan pipeline and Qt Quick Vulkan (Qt Quick
  # Metal on macOS, phase VK24). The test shows a window.
  add_test(NAME EditorPreviewPresentTrajectoryTest.VulkanSubmitWriteToFrameSwapped
    COMMAND $<TARGET_FILE:EditorPreviewPresentTrajectoryTest>
  )
  set_tests_properties(EditorPreviewPresentTrajectoryTest.VulkanSubmitWriteToFrameSwapped PROPERTIES
    LABELS "gpu;vulkan;preview_performance"
    TIMEOUT 1800
    WORKING_DIRECTORY $<TARGET_FILE_DIR:EditorPreviewPresentTrajectoryTest>
  )
endif()

add_executable(LanguageManagerTest
    ${ALCEDO_TEST_ROOT}/ui/language_manager_test.cpp
)
target_include_directories(LanguageManagerTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(LanguageManagerTest
    PRIVATE
        AlcedoInProcessTestMain
        UiLocalization
        GTest::gtest
        Qt6::Test
        Qt6::Core
        Qt6::Qml
)
alcedo_ui_gtest_discover_tests(LanguageManagerTest TEST_PREFIX "LanguageManagerTest.")
alcedo_register_test_target(LanguageManagerTest ui)

# PR93-176 zh_CN plan: focused catalog audit. Parses the TS source of truth,
# then loads the compiled QM produced by alcedo_main_lrelease to prove the
# packaged catalog translates one QML and one C++ context.
add_executable(SimplifiedChineseCatalogTest
    ${ALCEDO_TEST_ROOT}/ui/simplified_chinese_catalog_test.cpp
)
target_include_directories(SimplifiedChineseCatalogTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(SimplifiedChineseCatalogTest
    PRIVATE
        AlcedoInProcessTestMain
        GTest::gtest
        Qt6::Core
)
target_compile_definitions(SimplifiedChineseCatalogTest
    PRIVATE ALCEDO_ZH_CN_TS_FILE="${ALCEDO_SRC_DIR}/ui/alcedo_main/i18n/alcedo_main_zh_CN.ts"
    PRIVATE ALCEDO_ZH_CN_QM_FILE="${CMAKE_BINARY_DIR}/alcedo_studio/src/alcedo_main_zh_CN.qm"
)
add_dependencies(SimplifiedChineseCatalogTest alcedo_main_lrelease)
alcedo_ui_gtest_discover_tests(SimplifiedChineseCatalogTest
    TEST_PREFIX "SimplifiedChineseCatalogTest."
    PROPERTIES LABELS "workspace_qml;i18n")
alcedo_register_test_target(SimplifiedChineseCatalogTest ui)

# Phase 6C-5 Phase 6C: production-style A-to-B integration test.
add_executable(EditorCheckpointNavigationTest
    ${ALCEDO_TEST_ROOT}/integration/editor_checkpoint_navigation_test.cpp
    ${ALCEDO_TEST_ROOT}/ui/main_qml_test_fixture.cpp
    ${ALCEDO_TEST_ROOT}/ui/widget_test_main.cpp
)
target_include_directories(EditorCheckpointNavigationTest
    PUBLIC ${ALCEDO_INCLUDE_DIR}
    PRIVATE ${ALCEDO_TEST_DIR}
)
target_link_libraries(EditorCheckpointNavigationTest
    PRIVATE
        AlbumBackendLib
        GTest::gtest
        Qt6::Core
        Qt6::Test
        Qt6::Qml
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::QuickEffects
        Qt6::Svg
        Qt6::Widgets
)
target_compile_definitions(EditorCheckpointNavigationTest
    PRIVATE ALCEDO_TEST_SRC_DIR="${ALCEDO_SRC_DIR}"
)
alcedo_ui_gtest_discover_tests(EditorCheckpointNavigationTest
    TEST_PREFIX "EditorCheckpointNavigationTest."
    PROPERTIES LABELS "workspace_qml;interaction_policy;integration")
alcedo_register_test_target(EditorCheckpointNavigationTest ui)
alcedo_link_quickqanava_qml(EditorCheckpointNavigationTest)

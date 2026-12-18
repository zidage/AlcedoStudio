# Application-service test target ownership.
set(ALCEDO_TEST_APP_ROOT "${ALCEDO_TEST_ROOT}/app")
include("${ALCEDO_TEST_ROOT}/cmake/AlcedoTestRegistration.cmake")

add_executable(ProjectMaintenanceServiceTest ${ALCEDO_TEST_ROOT}/app/project_maintenance_service_test.cpp)
target_include_directories(ProjectMaintenanceServiceTest PRIVATE ${ALCEDO_INCLUDE_DIR})
target_link_libraries(ProjectMaintenanceServiceTest PRIVATE ProjectMaintenanceService GTest::gtest_main)
gtest_discover_tests(ProjectMaintenanceServiceTest TEST_PREFIX "ProjectMaintenanceServiceTest."
  PROPERTIES LABELS "ci_core_flow")
alcedo_copy_duckdb_fts_extension(ProjectMaintenanceServiceTest)
alcedo_register_test_target(ProjectMaintenanceServiceTest app ci_core)

add_executable(ProjectMaintenanceStorageTest ${ALCEDO_TEST_ROOT}/app/project_maintenance_storage_test.cpp)
target_include_directories(ProjectMaintenanceStorageTest PRIVATE ${ALCEDO_INCLUDE_DIR})
target_link_libraries(ProjectMaintenanceStorageTest PRIVATE ProjectMaintenanceService GTest::gtest_main)
gtest_discover_tests(ProjectMaintenanceStorageTest TEST_PREFIX "ProjectMaintenanceStorageTest."
  PROPERTIES LABELS "ci_core_flow")
alcedo_copy_duckdb_fts_extension(ProjectMaintenanceStorageTest)
alcedo_register_test_target(ProjectMaintenanceStorageTest app ci_core)

add_executable(ProjectMaintenanceApplyTest ${ALCEDO_TEST_ROOT}/app/project_maintenance_apply_test.cpp)
target_include_directories(ProjectMaintenanceApplyTest PRIVATE ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(ProjectMaintenanceApplyTest PRIVATE ProjectMaintenanceService ImportService GTest::gtest_main)
target_compile_definitions(ProjectMaintenanceApplyTest PRIVATE ALCEDO_RASTER_FIXTURE_DIR="${ALCEDO_TEST_ROOT}/resources/raster")
gtest_discover_tests(ProjectMaintenanceApplyTest TEST_PREFIX "ProjectMaintenanceApplyTest."
  PROPERTIES LABELS "ci_core_flow")
alcedo_copy_duckdb_fts_extension(ProjectMaintenanceApplyTest)
alcedo_register_test_target(ProjectMaintenanceApplyTest app ci_core)

add_executable(UpdateManifestTest ${ALCEDO_TEST_ROOT}/app/update_manifest_test.cpp)
target_include_directories(UpdateManifestTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(UpdateManifestTest PRIVATE UpdateService unofficial::ed25519::ed25519
    GTest::gtest_main)
gtest_discover_tests(UpdateManifestTest TEST_PREFIX "UpdateManifestTest."
    PROPERTIES LABELS "ci_core_flow")
alcedo_register_test_target(UpdateManifestTest app ci_core)

# Mounted folder scan change list (mounted_folder_plan.md, MF3): each rule of section 2.4 on a
# fake directory listing and a fake fingerprint function.
add_executable(MountScanChangeListTest ${ALCEDO_TEST_ROOT}/app/mount_scan_change_list_test.cpp)
target_include_directories(MountScanChangeListTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(MountScanChangeListTest PRIVATE MountScanChangeList GTest::gtest_main)
gtest_discover_tests(MountScanChangeListTest TEST_PREFIX "MountScanChangeListTest."
    PROPERTIES LABELS "ci_core_flow;mounted_folder")
alcedo_register_test_target(MountScanChangeListTest app ci_core)

add_executable(LutPackageManifestTest ${ALCEDO_TEST_ROOT}/app/lut_package_manifest_test.cpp)
target_include_directories(LutPackageManifestTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(LutPackageManifestTest PRIVATE LutPackageManifest
    unofficial::ed25519::ed25519 GTest::gtest_main)
gtest_discover_tests(LutPackageManifestTest TEST_PREFIX "LutPackageManifestTest."
    PROPERTIES LABELS "ci_core_flow")
alcedo_register_test_target(LutPackageManifestTest app ci_core)

add_executable(LutLibraryServiceTest
    ${ALCEDO_TEST_ROOT}/app/lut_library_service_test.cpp
    ${ALCEDO_TEST_ROOT}/app/lut_library_remembered_encodings_test.cpp
    ${ALCEDO_TEST_ROOT}/app/lut_resource_resolution_test.cpp
    ${ALCEDO_TEST_ROOT}/app/download_service_test_main.cpp)
target_include_directories(LutLibraryServiceTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(LutLibraryServiceTest PRIVATE LutLibraryService GTest::gtest Qt6::Test)
gtest_discover_tests(LutLibraryServiceTest TEST_PREFIX "LutLibraryServiceTest."
    PROPERTIES LABELS "ci_core_flow")
alcedo_register_test_target(LutLibraryServiceTest app ci_core)

# DCP folder setting and scans of the Camera Profiles settings page (DCP plan C2).
add_executable(CameraProfileLibraryServiceTest
    ${ALCEDO_TEST_ROOT}/app/camera_profile_library_service_test.cpp
    ${ALCEDO_TEST_ROOT}/app/download_service_test_main.cpp)
target_include_directories(CameraProfileLibraryServiceTest PUBLIC ${ALCEDO_INCLUDE_DIR}
    ${ALCEDO_TEST_ROOT})
target_link_libraries(CameraProfileLibraryServiceTest PRIVATE CameraProfileLibraryService
    GTest::gtest Qt6::Test)
gtest_discover_tests(CameraProfileLibraryServiceTest TEST_PREFIX "CameraProfileLibraryServiceTest."
    PROPERTIES LABELS "ci_core_flow")
alcedo_register_test_target(CameraProfileLibraryServiceTest app ci_core)

# RAW import look in QSettings (#918).
add_executable(RawImportLookSettingsTest
    ${ALCEDO_TEST_ROOT}/app/raw_import_look_settings_test.cpp
    ${ALCEDO_TEST_ROOT}/app/download_service_test_main.cpp)
target_include_directories(RawImportLookSettingsTest PUBLIC ${ALCEDO_INCLUDE_DIR}
    ${ALCEDO_TEST_ROOT})
target_link_libraries(RawImportLookSettingsTest PRIVATE RawImportLookSettings GTest::gtest)
gtest_discover_tests(RawImportLookSettingsTest TEST_PREFIX "RawImportLookSettingsTest."
    PROPERTIES LABELS "ci_core_flow")
alcedo_register_test_target(RawImportLookSettingsTest app ci_core)

add_executable(LutPackageServiceTest
    ${ALCEDO_TEST_ROOT}/app/lut_package_service_test.cpp
    ${ALCEDO_TEST_ROOT}/app/download_service_test_main.cpp)
target_include_directories(LutPackageServiceTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_compile_definitions(LutPackageServiceTest PRIVATE
    ALCEDO_FAKE_ARIA2_PATH="$<TARGET_FILE:DownloadServiceFakeAria2>"
    ALCEDO_LUT_METADATA_FIXTURE_DIR="${ALCEDO_TEST_ROOT}/resources/lut_metadata")
target_link_libraries(LutPackageServiceTest PRIVATE LutPackageService LibArchive::LibArchive
    JSON unofficial::ed25519::ed25519 GTest::gtest Qt6::Test)
add_dependencies(LutPackageServiceTest DownloadServiceFakeAria2)
gtest_discover_tests(LutPackageServiceTest TEST_PREFIX "LutPackageServiceTest."
    PROPERTIES LABELS "ci_core_flow")
alcedo_register_test_target(LutPackageServiceTest app ci_core)

# Live checks of the deployed LUT feed (network, aria2c). Every case skips unless
# ALCEDO_LUT_LIVE_FEED_URL and ALCEDO_ARIA2C_BINARY are set.
add_executable(LutPackageLiveFeedTest
    ${ALCEDO_TEST_ROOT}/app/lut_package_live_feed_test.cpp
    ${ALCEDO_TEST_ROOT}/app/download_service_test_main.cpp)
target_include_directories(LutPackageLiveFeedTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(LutPackageLiveFeedTest PRIVATE LutPackageService unofficial::ed25519::ed25519
    GTest::gtest Qt6::Test)
gtest_discover_tests(LutPackageLiveFeedTest TEST_PREFIX "LutPackageLiveFeedTest."
    PROPERTIES LABELS "live_network")
alcedo_register_test_target(LutPackageLiveFeedTest app)

add_executable(AiModelPackageManifestTest ${ALCEDO_TEST_ROOT}/app/ai_model_package_manifest_test.cpp)
target_include_directories(AiModelPackageManifestTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_compile_definitions(AiModelPackageManifestTest PRIVATE
    ALCEDO_AI_MODEL_PACKAGE_FIXTURE_DIR="${ALCEDO_TEST_ROOT}/resources/ai_model_packages")
target_link_libraries(AiModelPackageManifestTest PRIVATE AiModelPackageManifest
    unofficial::ed25519::ed25519 GTest::gtest_main)
gtest_discover_tests(AiModelPackageManifestTest TEST_PREFIX "AiModelPackageManifestTest."
    PROPERTIES LABELS "ci_core_flow")
alcedo_register_test_target(AiModelPackageManifestTest app ci_core)

# AI model package feed check, install, status, statement, recovery, background task, and the
# shared download admission (AI Models plan, AM1).
add_executable(AiModelPackageServiceTest
    ${ALCEDO_TEST_ROOT}/app/ai_model_package_service_test.cpp
    ${ALCEDO_TEST_ROOT}/app/download_service_test_main.cpp)
target_include_directories(AiModelPackageServiceTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_compile_definitions(AiModelPackageServiceTest PRIVATE
    ALCEDO_FAKE_ARIA2_PATH="$<TARGET_FILE:DownloadServiceFakeAria2>"
    ALCEDO_AI_MODEL_PACKAGE_FIXTURE_DIR="${ALCEDO_TEST_ROOT}/resources/ai_model_packages")
target_link_libraries(AiModelPackageServiceTest PRIVATE AiModelPackageService
    AiModelDownloadTaskPublisher PackageArchive LibArchive::LibArchive JSON
    unofficial::ed25519::ed25519 GTest::gtest Qt6::Test)
add_dependencies(AiModelPackageServiceTest DownloadServiceFakeAria2)
gtest_discover_tests(AiModelPackageServiceTest TEST_PREFIX "AiModelPackageServiceTest."
    PROPERTIES LABELS "ci_core_flow")
alcedo_register_test_target(AiModelPackageServiceTest app ci_core)

add_executable(DownloadServiceFakeAria2
    ${ALCEDO_TEST_ROOT}/app/download_service_fake_aria2.cpp)
target_link_libraries(DownloadServiceFakeAria2 PRIVATE Qt6::Core)
alcedo_register_test_target(DownloadServiceFakeAria2 app)

# aria2c stand-in that answers the JSON-RPC calls of DownloadService and serves files from a
# source directory (CLIP model install tests, AI Models plan AM3).
add_executable(DownloadServiceRpcFakeAria2
    ${ALCEDO_TEST_ROOT}/app/download_service_rpc_fake_aria2.cpp)
target_link_libraries(DownloadServiceRpcFakeAria2 PRIVATE Qt6::Core Qt6::Network)
alcedo_register_test_target(DownloadServiceRpcFakeAria2 app)

# The C++ CLIP catalog equals the shared catalog file that the Rust catalog test also reads.
add_executable(ModelAssetCatalogTest ${ALCEDO_TEST_ROOT}/app/model_asset_catalog_test.cpp)
target_include_directories(ModelAssetCatalogTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_compile_definitions(ModelAssetCatalogTest PRIVATE
    ALCEDO_CLIP_MODEL_CATALOG_FIXTURE="${ALCEDO_TEST_ROOT}/resources/clip_model_catalog/clip_model_profiles.json")
target_link_libraries(ModelAssetCatalogTest PRIVATE ModelDownloadService JSON GTest::gtest_main)
gtest_discover_tests(ModelAssetCatalogTest TEST_PREFIX "ModelAssetCatalogTest."
    PROPERTIES LABELS "ci_core_flow")
alcedo_register_test_target(ModelAssetCatalogTest app ci_core)

add_executable(DownloadServiceTest
    ${ALCEDO_TEST_ROOT}/app/download_service_test.cpp
    ${ALCEDO_TEST_ROOT}/app/download_service_test_main.cpp)
target_include_directories(DownloadServiceTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_compile_definitions(DownloadServiceTest PRIVATE
    ALCEDO_FAKE_ARIA2_PATH="$<TARGET_FILE:DownloadServiceFakeAria2>")
target_link_libraries(DownloadServiceTest PRIVATE DownloadService GTest::gtest Qt6::Test)
add_dependencies(DownloadServiceTest DownloadServiceFakeAria2)
gtest_discover_tests(DownloadServiceTest TEST_PREFIX "DownloadServiceTest."
    PROPERTIES LABELS "ci_core_flow")
alcedo_register_test_target(DownloadServiceTest app ci_core)

if(WIN32)
    add_executable(UpdateInstallerWindowsTest
        ${ALCEDO_TEST_ROOT}/app/update_installer_windows_test.cpp)
    target_include_directories(UpdateInstallerWindowsTest PUBLIC ${ALCEDO_INCLUDE_DIR})
    target_link_libraries(UpdateInstallerWindowsTest
        PRIVATE UpdateInstallerWindows GTest::gtest_main)
    gtest_discover_tests(UpdateInstallerWindowsTest
        TEST_PREFIX "UpdateInstallerWindowsTest."
        PROPERTIES LABELS "ci_core_flow")
    alcedo_register_test_target(UpdateInstallerWindowsTest app ci_core)
endif()

add_executable(EditorAdjustmentPipelineTest ${ALCEDO_TEST_ROOT}/app/editor_adjustment_pipeline_test.cpp)
target_include_directories(EditorAdjustmentPipelineTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(EditorAdjustmentPipelineTest
    PRIVATE GTest::gtest_main EditorAdjustmentPipeline EditPipeline JSON ThreadPool)
gtest_discover_tests(EditorAdjustmentPipelineTest TEST_PREFIX "EditorAdjustmentPipelineTest.")
alcedo_register_test_target(EditorAdjustmentPipelineTest app)

add_executable(EditorPipelineCommandServiceTest
    ${ALCEDO_TEST_ROOT}/app/editor_pipeline_command_service_test.cpp)
target_include_directories(EditorPipelineCommandServiceTest
    PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(EditorPipelineCommandServiceTest
    PRIVATE GTest::gtest_main EditorPipelineCommandService EditGraph EditRuntime JSON)
gtest_discover_tests(EditorPipelineCommandServiceTest
    TEST_PREFIX "EditorPipelineCommandServiceTest.")
alcedo_register_test_target(EditorPipelineCommandServiceTest app)

# AI Denoise integration plan, DN7: the switch as the ai_denoise key of the raw_decode field
# (write, history value, owned JSON, panel projection, paste).
add_executable(EditorAiDenoiseSwitchTest
    ${ALCEDO_TEST_ROOT}/app/editor_ai_denoise_switch_test.cpp)
target_include_directories(EditorAiDenoiseSwitchTest
    PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(EditorAiDenoiseSwitchTest
    PRIVATE GTest::gtest_main AdjustmentTransferService PipelineHistoryApplier
            EditorPipelineCommandService EditorPanelProjection EditGraph EditMaskCore EditRuntime
            JSON)
gtest_discover_tests(EditorAiDenoiseSwitchTest
    TEST_PREFIX "EditorAiDenoiseSwitchTest.")
alcedo_register_test_target(EditorAiDenoiseSwitchTest app)

add_executable(EditorPanelProjectionTest
    ${ALCEDO_TEST_ROOT}/app/editor_panel_projection_test.cpp)
target_include_directories(EditorPanelProjectionTest
    PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(EditorPanelProjectionTest
    PRIVATE GTest::gtest_main EditorPanelProjection EditorParameterWrite EditGraph JSON)
gtest_discover_tests(EditorPanelProjectionTest
    TEST_PREFIX "EditorPanelProjectionTest.")
alcedo_register_test_target(EditorPanelProjectionTest app)

add_executable(EditorParameterCatalogTest
    ${ALCEDO_TEST_ROOT}/app/editor_parameter_catalog_test.cpp)
target_include_directories(EditorParameterCatalogTest
    PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(EditorParameterCatalogTest
    PRIVATE GTest::gtest_main EditorParameterCatalog EditorParameterWrite EditGraph JSON)
gtest_discover_tests(EditorParameterCatalogTest
    TEST_PREFIX "EditorParameterCatalogTest.")
alcedo_register_test_target(EditorParameterCatalogTest app)

# The Clarity and Sharpen fields of the DRT/Post finish and of each Color Grade (#1494): catalog,
# owner routing, write, projection, history, paste, and a document written before the Grade values.
add_executable(EditorDetailFieldsTest
    ${ALCEDO_TEST_ROOT}/app/editor_detail_fields_test.cpp)
target_include_directories(EditorDetailFieldsTest
    PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_compile_definitions(EditorDetailFieldsTest PRIVATE
    ALCEDO_COMPAT_FIXTURE_DIR="${ALCEDO_TEST_ROOT}/resources/compat")
target_link_libraries(EditorDetailFieldsTest
    PRIVATE GTest::gtest_main AdjustmentTransferService PipelineHistoryApplier
            EditorPipelineCommandService EditorPanelProjection EditorParameterCatalog
            EditorParameterWrite EditGraph EditMaskCore EditRuntime JSON)
gtest_discover_tests(EditorDetailFieldsTest
    TEST_PREFIX "EditorDetailFieldsTest.")
alcedo_register_test_target(EditorDetailFieldsTest app)

add_executable(VersionNameRulesTest
    ${ALCEDO_TEST_ROOT}/app/version_name_rules_test.cpp)
target_include_directories(VersionNameRulesTest
    PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(VersionNameRulesTest
    PRIVATE GTest::gtest_main VersionNameRules)
gtest_discover_tests(VersionNameRulesTest
    TEST_PREFIX "VersionNameRulesTest.")
alcedo_register_test_target(VersionNameRulesTest app)

add_executable(EditorAdjustmentContextTest
    ${ALCEDO_TEST_ROOT}/app/editor_adjustment_context_test.cpp)
target_include_directories(EditorAdjustmentContextTest
    PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(EditorAdjustmentContextTest
    PRIVATE GTest::gtest_main EditorPanelProjection EditGraph Image)
gtest_discover_tests(EditorAdjustmentContextTest
    TEST_PREFIX "EditorAdjustmentContextTest.")
alcedo_register_test_target(EditorAdjustmentContextTest app)

add_executable(PipelineHistoryApplierTest
    ${ALCEDO_TEST_ROOT}/app/pipeline_history_applier_test.cpp)
target_include_directories(PipelineHistoryApplierTest
    PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR} ${ALCEDO_TEST_ROOT}/edit/graph)
target_link_libraries(PipelineHistoryApplierTest
    PRIVATE GTest::gtest_main PipelineHistoryApplier EditMaskCore)
gtest_discover_tests(PipelineHistoryApplierTest
    TEST_PREFIX "PipelineHistoryApplierTest."
    PROPERTIES LABELS "ci_core_flow;edit;history")
alcedo_register_test_target(PipelineHistoryApplierTest app)

add_executable(EditorNodeGraphProjectionTest
    ${ALCEDO_TEST_ROOT}/app/editor_node_graph_projection_test.cpp)
target_include_directories(EditorNodeGraphProjectionTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(EditorNodeGraphProjectionTest
    PRIVATE GTest::gtest_main EditorNodeGraphProjection EditGraph)
gtest_discover_tests(EditorNodeGraphProjectionTest
    TEST_PREFIX "EditorNodeGraphProjectionTest."
    PROPERTIES LABELS "ci_core_flow;edit;nodes")
alcedo_register_test_target(EditorNodeGraphProjectionTest app)

add_executable(EditorNodeGraphDraftTest
    ${ALCEDO_TEST_ROOT}/app/editor_node_graph_draft_test.cpp)
target_include_directories(EditorNodeGraphDraftTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(EditorNodeGraphDraftTest
    PRIVATE GTest::gtest_main EditorNodeGraphDraft EditGraph PipelineHistoryApplier)
gtest_discover_tests(EditorNodeGraphDraftTest
    TEST_PREFIX "EditorNodeGraphDraftTest."
    PROPERTIES LABELS "ci_core_flow;edit;nodes")
alcedo_register_test_target(EditorNodeGraphDraftTest app)

add_executable(PipelineGraphTopologyDeltaTest
    ${ALCEDO_TEST_ROOT}/edit/graph/pipeline_graph_topology_delta_test.cpp)
target_include_directories(PipelineGraphTopologyDeltaTest
    PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(PipelineGraphTopologyDeltaTest
    PRIVATE GTest::gtest_main PipelineHistoryApplier EditGraph)
gtest_discover_tests(PipelineGraphTopologyDeltaTest
    TEST_PREFIX "PipelineGraphTopologyDeltaTest."
    PROPERTIES LABELS "ci_core_flow;edit;graph")
alcedo_register_test_target(PipelineGraphTopologyDeltaTest app)

add_executable(DocumentTransferTest
    ${ALCEDO_TEST_ROOT}/app/document_transfer_test.cpp)
target_include_directories(DocumentTransferTest
    PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR} ${ALCEDO_TEST_ROOT}/edit/graph)
target_link_libraries(DocumentTransferTest
    PRIVATE GTest::gtest_main AdjustmentTransferService PipelineHistoryApplier
            EditorPipelineCommandService EditGraph EditMaskCore EditRuntime)
gtest_discover_tests(DocumentTransferTest
    TEST_PREFIX "DocumentTransferTest."
    PROPERTIES LABELS "ci_core_flow;edit;history")
alcedo_register_test_target(DocumentTransferTest app)

# Preset files: the safety rules of edit_presets_plan.md section 3, the writer, the preset item
# selection, and a mutation run of the reader and the Paste planner (PS1).
add_executable(PresetFileTest
    ${ALCEDO_TEST_ROOT}/app/preset_file_test.cpp)
target_include_directories(PresetFileTest
    PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR} ${ALCEDO_TEST_ROOT}/edit/graph)
target_link_libraries(PresetFileTest
    PRIVATE GTest::gtest_main PresetFile AdjustmentTransferService
            PipelineHistoryApplier EditorPipelineCommandService EditGraph EditMaskCore EditRuntime)
gtest_discover_tests(PresetFileTest
    TEST_PREFIX "PresetFileTest."
    PROPERTIES LABELS "ci_core_flow;edit")
alcedo_register_test_target(PresetFileTest app)

# Preset preview document and sensor key (edit_presets_plan.md, PS3): the preview equals a real
# Paste except for the sensor settings, which come from the current Version.
add_executable(PresetPreviewImageTest
    ${ALCEDO_TEST_ROOT}/app/preset_preview_image_test.cpp)
target_include_directories(PresetPreviewImageTest
    PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR} ${ALCEDO_TEST_ROOT}/edit/graph)
target_link_libraries(PresetPreviewImageTest
    PRIVATE GTest::gtest_main BrowserPreviewImage AdjustmentTransferService PipelineHistoryApplier
            EditorPipelineCommandService PipelineHistory EditGraph EditMaskCore EditRuntime)
gtest_discover_tests(PresetPreviewImageTest
    TEST_PREFIX "PresetPreviewImageTest."
    PROPERTIES LABELS "ci_core_flow;edit")
alcedo_register_test_target(PresetPreviewImageTest app)

# Preset folder owner: scan, package cache, and file operations (edit_presets_plan.md, PS1).
add_executable(PresetLibraryServiceTest
    ${ALCEDO_TEST_ROOT}/app/preset_library_service_test.cpp
    ${ALCEDO_TEST_ROOT}/app/download_service_test_main.cpp)
target_include_directories(PresetLibraryServiceTest
    PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(PresetLibraryServiceTest
    PRIVATE PresetLibraryService PipelineHistoryApplier EditorPipelineCommandService EditGraph
            GTest::gtest Qt6::Test)
gtest_discover_tests(PresetLibraryServiceTest
    TEST_PREFIX "PresetLibraryServiceTest."
    PROPERTIES LABELS "ci_core_flow")
alcedo_register_test_target(PresetLibraryServiceTest app)

# NM10.3 read-only Version catalog: inactive-Version replay with no live-state
# mutation, backbone ordering, instance identity, aggregate Masks row, DRT/Post
# ownership, and fail-closed replay errors.
add_executable(AdjustmentTransferCatalogTest
    ${ALCEDO_TEST_ROOT}/app/adjustment_transfer_catalog_test.cpp)
target_include_directories(AdjustmentTransferCatalogTest
    PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR} ${ALCEDO_TEST_ROOT}/edit/graph)
target_link_libraries(AdjustmentTransferCatalogTest
    PRIVATE GTest::gtest_main AdjustmentTransferCatalog PipelineHistoryApplier
            EditorPipelineCommandService EditGraph EditMaskCore PipelineHistory)
gtest_discover_tests(AdjustmentTransferCatalogTest
    TEST_PREFIX "AdjustmentTransferCatalogTest."
    PROPERTIES LABELS "ci_core_flow;edit;history")
alcedo_register_test_target(AdjustmentTransferCatalogTest app ci_core)

# Sleeve operations of the mount scan (mounted_folder_plan.md, MF4): the tree of a mount through
# SleeveServiceImpl and a real project database.
add_executable(MountTreeTest ${ALCEDO_TEST_ROOT}/app/mount_tree_test.cpp)
target_include_directories(MountTreeTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(MountTreeTest PRIVATE FSService GTest::gtest_main)
gtest_discover_tests(MountTreeTest TEST_PREFIX "MountTreeTest."
  PROPERTIES LABELS "mounted_folder")
alcedo_register_test_target(MountTreeTest app)

# Mounted folder service (mounted_folder_plan.md, MF4): real temporary directories and a real
# project database.
add_executable(MountServiceTest ${ALCEDO_TEST_ROOT}/app/mount_service_test.cpp)
target_include_directories(MountServiceTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(MountServiceTest
  StorageInvariantsTestSupport MountService ImportService ProjectService PipelineMgmtService
  OpenImageIO::OpenImageIO GTest::gtest_main)
gtest_discover_tests(MountServiceTest TEST_PREFIX "MountServiceTest."
  PROPERTIES LABELS "mounted_folder")
alcedo_copy_duckdb_fts_extension(MountServiceTest)
alcedo_register_test_target(MountServiceTest app)

# Album operations on a mounted folder (mounted_folder_plan.md, MF5): the named refusal of the
# sleeve service and a real project database.
add_executable(AlbumBrowseServiceMountTest ${ALCEDO_TEST_ROOT}/app/album_browse_service_mount_test.cpp)
target_include_directories(AlbumBrowseServiceMountTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(AlbumBrowseServiceMountTest PRIVATE ProjectService GTest::gtest_main)
gtest_discover_tests(AlbumBrowseServiceMountTest TEST_PREFIX "AlbumBrowseServiceMountTest."
  PROPERTIES LABELS "mounted_folder")
alcedo_register_test_target(AlbumBrowseServiceMountTest app)

add_executable(ImportServiceTest ${ALCEDO_TEST_ROOT}/app/import_service_test.cpp)
target_include_directories(ImportServiceTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(ImportServiceTest StorageInvariantsTestSupport ImportService ProjectService GTest::gtest_main)

alcedo_register_test_target(ImportServiceTest app)

# Benchmark only: reads ALCEDO_IMPORT_BENCH_DIRS and is not registered with ctest.
add_executable(ImportThroughputBenchmark ${ALCEDO_TEST_ROOT}/app/import_throughput_benchmark.cpp)
target_include_directories(ImportThroughputBenchmark PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(ImportThroughputBenchmark
  ImportService ProjectService PipelineMgmtService ThumbnailService ExportService
  EditInput GTest::gtest_main)
alcedo_copy_duckdb_fts_extension(ImportThroughputBenchmark)
alcedo_register_test_target(ImportThroughputBenchmark app)

# Benchmark only: reads ALCEDO_PROJECT_OPEN_BENCH_FILE, ALCEDO_SLEEVE_BENCH_MOUNT_DIR, and
# ALCEDO_SLEEVE_BENCH_PROJECT_DIR, and is not registered with ctest.
add_executable(ProjectOpenBenchmark ${ALCEDO_TEST_ROOT}/app/project_open_benchmark.cpp)
target_include_directories(ProjectOpenBenchmark PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(ProjectOpenBenchmark
  ImportService ProjectService PipelineMgmtService ThumbnailService ExportService
  SleeveFilterService GTest::gtest_main)
if(WIN32)
  # GetProcessMemoryInfo for the memory of the node cache measurement.
  target_link_libraries(ProjectOpenBenchmark psapi)
endif()
alcedo_copy_duckdb_fts_extension(ProjectOpenBenchmark)
alcedo_register_test_target(ProjectOpenBenchmark app)

# Projects packed by earlier builds retain their committed documents and render on Vulkan
# (raster_image_input_plan.md, section 7.4).
add_executable(ProjectCompatibilityTest ${ALCEDO_TEST_ROOT}/app/project_compatibility_test.cpp)
target_include_directories(ProjectCompatibilityTest
  PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(ProjectCompatibilityTest
  StorageInvariantsTestSupport
  ThumbnailService ProjectService PipelineMgmtService PipelineHistory GTest::gtest_main)
target_compile_definitions(ProjectCompatibilityTest PRIVATE
  ALCEDO_COMPAT_FIXTURE_DIR="${ALCEDO_TEST_ROOT}/resources/compat")
gtest_discover_tests(ProjectCompatibilityTest TEST_PREFIX "ProjectCompatibilityTest."
  PROPERTIES LABELS "gpu;app")
alcedo_copy_duckdb_fts_extension(ProjectCompatibilityTest)
alcedo_register_test_target(ProjectCompatibilityTest app gpu)

add_executable(ImportContentClassificationTest
  ${ALCEDO_TEST_ROOT}/app/import_content_classification_test.cpp)
target_include_directories(ImportContentClassificationTest
  PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(ImportContentClassificationTest
  StorageInvariantsTestSupport
  ImportService ProjectService PipelineMgmtService OpenImageIO::OpenImageIO GTest::gtest_main)
target_compile_definitions(ImportContentClassificationTest PRIVATE
  ALCEDO_RASTER_FIXTURE_DIR="${ALCEDO_TEST_ROOT}/resources/raster")
gtest_discover_tests(ImportContentClassificationTest TEST_PREFIX "ImportContentClassificationTest."
  PROPERTIES LABELS "ci_core_flow")
alcedo_copy_duckdb_fts_extension(ImportContentClassificationTest)
alcedo_register_test_target(ImportContentClassificationTest app ci_core)

# DNG color profile is runtime-only: project tables hold the fingerprint, and the pipeline
# service binds the profile from the source file on load.
add_executable(PipelineDngProfileBindingTest
  ${ALCEDO_TEST_ROOT}/app/pipeline_dng_profile_binding_test.cpp)
target_include_directories(PipelineDngProfileBindingTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(PipelineDngProfileBindingTest
  ImportService ProjectService PipelineMgmtService OpenImageIO::OpenImageIO GTest::gtest_main)
gtest_discover_tests(PipelineDngProfileBindingTest TEST_PREFIX "PipelineDngProfileBindingTest."
  PROPERTIES LABELS "ci_core_flow")
alcedo_copy_duckdb_fts_extension(PipelineDngProfileBindingTest)
alcedo_register_test_target(PipelineDngProfileBindingTest app ci_core)

# DCP camera profile reference (dcp_camera_profile_plan.md, C4): the project stores the reference,
# and the field write, the history, and every load path bind it from the DCP library.
add_executable(PipelineDcpProfileBindingTest
  ${ALCEDO_TEST_ROOT}/app/pipeline_dcp_profile_binding_test.cpp)
target_include_directories(PipelineDcpProfileBindingTest PUBLIC ${ALCEDO_INCLUDE_DIR}
  ${ALCEDO_TEST_DIR})
target_link_libraries(PipelineDcpProfileBindingTest
  ImportService ProjectService PipelineMgmtService AdjustmentTransferService
  EditorPipelineCommandService PipelineHistoryApplier OpenImageIO::OpenImageIO
  GTest::gtest_main)
target_compile_definitions(PipelineDcpProfileBindingTest PRIVATE
  ALCEDO_COMPAT_FIXTURE_DIR="${ALCEDO_TEST_ROOT}/resources/compat")
gtest_discover_tests(PipelineDcpProfileBindingTest TEST_PREFIX "PipelineDcpProfileBindingTest."
  PROPERTIES LABELS "ci_core_flow")
alcedo_copy_duckdb_fts_extension(PipelineDcpProfileBindingTest)
alcedo_register_test_target(PipelineDcpProfileBindingTest app ci_core)

qt_add_executable(ImportPipelineDocumentTest
  ${ALCEDO_TEST_ROOT}/app/import_pipeline_document_test.cpp)
target_include_directories(ImportPipelineDocumentTest PRIVATE ${ALCEDO_INCLUDE_DIR})
target_link_libraries(ImportPipelineDocumentTest PRIVATE
  ImportService ProjectService PipelineMgmtService GTest::gtest_main)
gtest_discover_tests(ImportPipelineDocumentTest TEST_PREFIX "ImportPipelineDocumentTest."
  PROPERTIES LABELS "gpu;app;import;pipeline")
alcedo_register_test_target(ImportPipelineDocumentTest app)

add_executable(SleeveServiceTest ${ALCEDO_TEST_ROOT}/app/sleeve_service_test.cpp)
target_include_directories(SleeveServiceTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(SleeveServiceTest
  ProjectService
  PipelineMgmtService
  GTest::gtest_main)

alcedo_register_test_target(SleeveServiceTest app)

# Query embedding cache of natural-language search
# (docs/roadmap/alcedo_studio/ui/global_search_redesign_plan.md, Phase GS1).
add_executable(SemanticQueryEmbeddingCacheTest
  ${ALCEDO_TEST_ROOT}/app/semantic_query_embedding_cache_test.cpp)
target_include_directories(SemanticQueryEmbeddingCacheTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(SemanticQueryEmbeddingCacheTest SemanticQueryEmbeddingCache GTest::gtest_main)
gtest_discover_tests(SemanticQueryEmbeddingCacheTest TEST_PREFIX "SemanticQueryEmbeddingCacheTest."
  PROPERTIES LABELS "ci_core_flow")
alcedo_register_test_target(SemanticQueryEmbeddingCacheTest app ci_core)

# Calibration of the natural-language relevance rule against a real project (same plan,
# Phase GS1). Skipped unless ALCEDO_SEMANTIC_CALIBRATION_PROJECT and
# ALCEDO_SEMANTIC_CALIBRATION_QUERIES are set.
add_executable(SemanticRelevanceCalibrationTest
  ${ALCEDO_TEST_ROOT}/app/semantic_relevance_calibration_test.cpp)
target_include_directories(SemanticRelevanceCalibrationTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(SemanticRelevanceCalibrationTest ProjectService GTest::gtest_main)
gtest_discover_tests(SemanticRelevanceCalibrationTest
  TEST_PREFIX "SemanticRelevanceCalibrationTest.")
alcedo_copy_duckdb_extensions(SemanticRelevanceCalibrationTest)
alcedo_register_test_target(SemanticRelevanceCalibrationTest app)

add_executable(FilterServiceTest ${ALCEDO_TEST_ROOT}/app/filter_service_test.cpp)
target_include_directories(FilterServiceTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(FilterServiceTest StorageInvariantsTestSupport ImportService ProjectService SleeveFilterService GTest::gtest_main)
gtest_discover_tests(FilterServiceTest TEST_PREFIX "FilterServiceTest."
  PROPERTIES LABELS "ci_core_flow")

alcedo_copy_duckdb_fts_extension(FilterServiceTest)
alcedo_register_test_target(FilterServiceTest app ci_core)

# Library search recall table and latency benchmark
# (docs/roadmap/alcedo_studio/storage/library_search_and_project_size_plan.md, Phase S0).
# The local Nikon folder test and the benchmarks are DISABLED_ by default.
add_executable(LibrarySearchRecallTest ${ALCEDO_TEST_ROOT}/app/library_search_recall_test.cpp)
target_include_directories(LibrarySearchRecallTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(LibrarySearchRecallTest
  ImportService ProjectService SleeveFilterService GTest::gtest_main)
gtest_discover_tests(LibrarySearchRecallTest TEST_PREFIX "LibrarySearchRecallTest."
  PROPERTIES LABELS "ci_core_flow")
alcedo_copy_duckdb_fts_extension(LibrarySearchRecallTest)
alcedo_register_test_target(LibrarySearchRecallTest app ci_core)

add_executable(PhotoStackStoreTest ${ALCEDO_TEST_ROOT}/app/photo_stack_store_test.cpp)
target_include_directories(PhotoStackStoreTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(PhotoStackStoreTest
  StorageInvariantsTestSupport PhotoStackService ProjectService PipelineMgmtService GTest::gtest_main)
gtest_discover_tests(PhotoStackStoreTest TEST_PREFIX "PhotoStackStoreTest."
  PROPERTIES LABELS "ci_core_flow")
alcedo_copy_duckdb_fts_extension(PhotoStackStoreTest)
alcedo_register_test_target(PhotoStackStoreTest app ci_core)

add_executable(PhotoStackLifecycleTest
  ${ALCEDO_TEST_ROOT}/app/photo_stack_lifecycle_test.cpp
  ${ALCEDO_TEST_ROOT}/app/photo_stack_package_test.cpp)
target_include_directories(PhotoStackLifecycleTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(PhotoStackLifecycleTest
  PhotoStackService ProjectService PipelineMgmtService ImportService StorageInvariantsTestSupport
  OpenImageIO::OpenImageIO GTest::gtest_main)
gtest_discover_tests(PhotoStackLifecycleTest TEST_PREFIX "PhotoStackLifecycleTest."
  PROPERTIES LABELS "ci_core_flow")
alcedo_copy_duckdb_fts_extension(PhotoStackLifecycleTest)
alcedo_register_test_target(PhotoStackLifecycleTest app ci_core)

# Library sort, group, and import-time reads (album_sort_group_and_import_time_plan.md).
add_executable(AlbumStackQueryTest ${ALCEDO_TEST_ROOT}/app/album_stack_query_test.cpp)
target_include_directories(AlbumStackQueryTest PRIVATE ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(AlbumStackQueryTest PRIVATE PhotoStackService ProjectService PipelineMgmtService
  StorageInvariantsTestSupport GTest::gtest_main)
gtest_discover_tests(AlbumStackQueryTest TEST_PREFIX "AlbumStackQueryTest." PROPERTIES LABELS "ci_core_flow")
alcedo_copy_duckdb_fts_extension(AlbumStackQueryTest)
alcedo_register_test_target(AlbumStackQueryTest app ci_core)

add_executable(AlbumStackPagingTest ${ALCEDO_TEST_ROOT}/app/album_stack_paging_test.cpp)
target_include_directories(AlbumStackPagingTest PRIVATE ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(AlbumStackPagingTest PRIVATE PhotoStackService ProjectService PipelineMgmtService
  StorageInvariantsTestSupport GTest::gtest_main)
gtest_discover_tests(AlbumStackPagingTest TEST_PREFIX "AlbumStackPagingTest." PROPERTIES LABELS "ci_core_flow")
alcedo_copy_duckdb_fts_extension(AlbumStackPagingTest)
alcedo_register_test_target(AlbumStackPagingTest app ci_core)

add_executable(AlbumQueryTest ${ALCEDO_TEST_ROOT}/app/album_query_test.cpp)
target_include_directories(AlbumQueryTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(AlbumQueryTest
  ImportService ProjectService OpenImageIO::OpenImageIO GTest::gtest_main)
gtest_discover_tests(AlbumQueryTest TEST_PREFIX "AlbumQueryTest."
  PROPERTIES LABELS "ci_core_flow")
alcedo_copy_duckdb_fts_extension(AlbumQueryTest)
alcedo_register_test_target(AlbumQueryTest app ci_core)

# Storage reference model (#806): random library operations through the production write paths;
# album query results, orders, groups, and statistics against an in-memory model, and the storage
# invariant check (#805) after each operation.
add_executable(LibraryReferenceModelTest
  ${ALCEDO_TEST_ROOT}/app/library_reference_model_test.cpp)
target_include_directories(LibraryReferenceModelTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(LibraryReferenceModelTest
  StorageInvariantsTestSupport
  AdjustmentTransferService
  EditorPipelineCommandService
  ProjectService
  PipelineMgmtService
  PipelineHistory
  EditGraph
  Qt6::Core
  GTest::gtest_main)
gtest_discover_tests(LibraryReferenceModelTest TEST_PREFIX "LibraryReferenceModelTest."
  PROPERTIES LABELS "ci_core_flow")
alcedo_copy_duckdb_extensions(LibraryReferenceModelTest)
alcedo_register_test_target(LibraryReferenceModelTest app ci_core)

# Storage concurrent access (#809): library reads and writes of the production services on
# several threads for a fixed time, then the storage invariant check (#805). Run it with the
# AddressSanitizer build (preset win_debug_asan) and the ThreadSanitizer build (macos_debug_tsan).
add_executable(LibraryConcurrentAccessTest
  ${ALCEDO_TEST_ROOT}/app/library_concurrent_access_test.cpp)
target_include_directories(LibraryConcurrentAccessTest PUBLIC
  ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(LibraryConcurrentAccessTest
  StorageInvariantsTestSupport
  AdjustmentTransferService
  EditorPipelineCommandService
  ProjectService
  PipelineMgmtService
  PipelineHistory
  EditGraph
  SleeveFilterService
  GTest::gtest_main)
gtest_discover_tests(LibraryConcurrentAccessTest TEST_PREFIX "LibraryConcurrentAccessTest."
  PROPERTIES LABELS "ci_core_flow")
alcedo_copy_duckdb_extensions(LibraryConcurrentAccessTest)
alcedo_register_test_target(LibraryConcurrentAccessTest app ci_core)

# Writes the marked project of the alcedo-cli read comparison of two builds (#807,
# scripts/storage_cli_compare/compare_storage_cli_reads.py). Built only on request and not
# registered with ctest: the comparison script runs it.
add_executable(StorageCliCompareProjectWriter EXCLUDE_FROM_ALL
  ${ALCEDO_TEST_ROOT}/app/storage_cli_compare_project_writer.cpp)
target_include_directories(StorageCliCompareProjectWriter PUBLIC
  ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(StorageCliCompareProjectWriter
  StorageInvariantsTestSupport
  AdjustmentTransferService
  EditorPipelineCommandService
  ProjectService
  PipelineMgmtService
  PipelineHistory
  EditGraph
  GTest::gtest_main)
alcedo_copy_duckdb_extensions(StorageCliCompareProjectWriter)
alcedo_register_test_target(StorageCliCompareProjectWriter)

# StorageInvariantCheck <database> (#1191): the storage invariant check (#805) on a saved project
# database for the file management fuzz (scripts/file_fuzz/). Built with the test targets and
# not installed. Exit codes: 0 no broken row, 1 broken rows, 2 usage or read error.
add_executable(StorageInvariantCheck ${ALCEDO_TEST_ROOT}/app/storage_invariant_check_main.cpp)
target_include_directories(StorageInvariantCheck PRIVATE ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(StorageInvariantCheck PRIVATE StorageInvariantsTestSupport)
alcedo_copy_duckdb_extensions(StorageInvariantCheck)
# ci_core: the macOS CI build tree holds it for the scheduled fuzz step (#1193).
alcedo_register_test_target(StorageInvariantCheck app ci_core)

add_executable(StorageInvariantCheckTest ${ALCEDO_TEST_ROOT}/app/storage_invariant_check_test.cpp)
target_include_directories(StorageInvariantCheckTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(StorageInvariantCheckTest
  StorageInvariantsTestSupport ProjectService PipelineMgmtService Qt6::Core GTest::gtest_main)
target_compile_definitions(StorageInvariantCheckTest PRIVATE
  ALCEDO_STORAGE_INVARIANT_CHECK_PATH="$<TARGET_FILE:StorageInvariantCheck>")
add_dependencies(StorageInvariantCheckTest StorageInvariantCheck)
gtest_discover_tests(StorageInvariantCheckTest TEST_PREFIX "StorageInvariantCheckTest.")
alcedo_copy_duckdb_extensions(StorageInvariantCheckTest)
alcedo_register_test_target(StorageInvariantCheckTest app)

# Typed Image and AI search columns and the SQL that reads them (same plan, Phase S3).
add_executable(LibrarySearchColumnsTest ${ALCEDO_TEST_ROOT}/app/library_search_columns_test.cpp)
target_include_directories(LibrarySearchColumnsTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(LibrarySearchColumnsTest
  ProjectService SleeveFilterService GTest::gtest_main)
gtest_discover_tests(LibrarySearchColumnsTest TEST_PREFIX "LibrarySearchColumnsTest."
  PROPERTIES LABELS "ci_core_flow")
alcedo_copy_duckdb_fts_extension(LibrarySearchColumnsTest)
alcedo_register_test_target(LibrarySearchColumnsTest app ci_core)

add_executable(LibrarySearchBenchmarkTest
  ${ALCEDO_TEST_ROOT}/app/library_search_benchmark_test.cpp)
target_include_directories(LibrarySearchBenchmarkTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(LibrarySearchBenchmarkTest
  ProjectService SleeveFilterService Qt6::Core GTest::gtest_main)
gtest_discover_tests(LibrarySearchBenchmarkTest TEST_PREFIX "LibrarySearchBenchmarkTest.")
alcedo_copy_duckdb_fts_extension(LibrarySearchBenchmarkTest)
alcedo_register_test_target(LibrarySearchBenchmarkTest app)
if(WIN32)
  target_link_libraries(LibrarySearchBenchmarkTest psapi)
endif()

# Memory use of library writes (same plan, Phase S6). Windows only: reads the process
# private bytes (process_memory_test_support.hpp).
if(WIN32)
  add_executable(LibraryBuildMemoryTest ${ALCEDO_TEST_ROOT}/app/library_build_memory_test.cpp)
  target_include_directories(LibraryBuildMemoryTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
  target_link_libraries(LibraryBuildMemoryTest ProjectService psapi GTest::gtest_main)
  gtest_discover_tests(LibraryBuildMemoryTest TEST_PREFIX "LibraryBuildMemoryTest.")
  alcedo_copy_duckdb_fts_extension(LibraryBuildMemoryTest)
  alcedo_register_test_target(LibraryBuildMemoryTest app)
endif()

add_executable(SearchQueryClassifierTest ${ALCEDO_TEST_ROOT}/app/search_query_classifier_test.cpp)
target_include_directories(SearchQueryClassifierTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(SearchQueryClassifierTest SleeveFilterService GTest::gtest_main)
gtest_discover_tests(SearchQueryClassifierTest TEST_PREFIX "SearchQueryClassifierTest.")
alcedo_register_test_target(SearchQueryClassifierTest app)

add_executable(SearchQueryParserTest ${ALCEDO_TEST_ROOT}/app/search_query_parser_test.cpp)
target_include_directories(SearchQueryParserTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(SearchQueryParserTest SleeveFilterService GTest::gtest_main)
gtest_discover_tests(SearchQueryParserTest TEST_PREFIX "SearchQueryParserTest."
  PROPERTIES LABELS "ci_core_flow")
alcedo_register_test_target(SearchQueryParserTest app ci_core)

add_executable(PipelineMapperTest ${ALCEDO_TEST_ROOT}/app/pipeline_service_test.cpp)
target_include_directories(PipelineMapperTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(PipelineMapperTest
  ProjectService PipelineMgmtService PipelineHistoryApplier EditorWorkingDocument
  GTest::gtest_main)
gtest_discover_tests(PipelineMapperTest TEST_PREFIX "PipelineMapperTest."
  PROPERTIES LABELS "ci_core_flow")

alcedo_register_test_target(PipelineMapperTest app ci_core)

# AI Denoise integration plan, DN8: the switch written into a stored history.
add_executable(AiDenoiseHistoryWriteTest ${ALCEDO_TEST_ROOT}/app/ai_denoise_history_write_test.cpp)
target_include_directories(AiDenoiseHistoryWriteTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(AiDenoiseHistoryWriteTest
  AiDenoiseHistoryWrite ProjectService PipelineMgmtService PipelineHistoryApplier
  GTest::gtest_main)
gtest_discover_tests(AiDenoiseHistoryWriteTest TEST_PREFIX "AiDenoiseHistoryWriteTest.")
alcedo_register_test_target(AiDenoiseHistoryWriteTest app)

# Phase 6C-8: Mini-Git-based Paste and Merge tests using the project fixture.
add_executable(AdjustmentTransferServiceMiniGitTest
  ${ALCEDO_TEST_ROOT}/app/adjustment_transfer_service_mini_git_test.cpp)
target_include_directories(AdjustmentTransferServiceMiniGitTest
  PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(AdjustmentTransferServiceMiniGitTest
  AdjustmentTransferService
  EditorPipelineCommandService
  EditorSessionTestSupport
  ProjectService
  PipelineMgmtService
  PipelineHistory
  EditGraph
  GTest::gtest_main
)
gtest_discover_tests(AdjustmentTransferServiceMiniGitTest
  TEST_PREFIX "AdjustmentTransferServiceMiniGitTest."
  PROPERTIES LABELS "ci_core_flow;editor_session")
alcedo_register_test_target(AdjustmentTransferServiceMiniGitTest app ci_core)

add_executable(AdjustmentTransferServiceTest
  ${ALCEDO_TEST_ROOT}/app/adjustment_transfer_service_test.cpp)
target_include_directories(AdjustmentTransferServiceTest
  PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(AdjustmentTransferServiceTest
  AdjustmentTransferService
  EditorPipelineCommandService
  EditorSessionTestSupport
  EditGraph
  PipelineHistory
  GTest::gtest_main
)
gtest_discover_tests(AdjustmentTransferServiceTest
  TEST_PREFIX "AdjustmentTransferServiceTest."
  PROPERTIES LABELS "ci_core_flow;edit;history")
alcedo_register_test_target(AdjustmentTransferServiceTest app ci_core)

# Phase 5A: application-layer editor session + render coordinator (no GPU/QML).
# EditorSessionCommandQueue is linked explicitly because the service's public
# header exposes the queue types while linking the queue library privately.
add_executable(EditorRenderCoordinatorTest ${ALCEDO_TEST_ROOT}/app/editor_render_coordinator_test.cpp)
target_include_directories(EditorRenderCoordinatorTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(EditorRenderCoordinatorTest
  EditorSessionService EditorSessionCommandQueue GTest::gtest_main)
gtest_discover_tests(EditorRenderCoordinatorTest TEST_PREFIX "EditorRenderCoordinatorTest."
  PROPERTIES LABELS "ci_core_flow")
alcedo_register_test_target(EditorRenderCoordinatorTest app ci_core)

# Focused editor-session / Mini-Git test fixtures (no production behavior).
add_library(EditorSessionTestSupport STATIC
  ${ALCEDO_TEST_ROOT}/support/editor_mini_git_project_fixture.cpp
  ${ALCEDO_TEST_ROOT}/support/editor_save_checkpoint_fixture.cpp
  ${ALCEDO_TEST_ROOT}/support/editor_session_navigation_fixture.cpp
)
target_include_directories(EditorSessionTestSupport
  PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(EditorSessionTestSupport
  PUBLIC
    EditorSaveCheckpointService
    EditorSessionLifecycle
    EditorSessionNavigationController
    EditorSessionEditController
    EditorSessionRenderController
    EditorMiniGitMaterializer
    ProjectService
    PipelineHistory
    EditGraph
    Storage
    GTest::gtest
)
alcedo_register_test_target(EditorSessionTestSupport app)

# EditorSaveCheckpointCoordinator owns the project-wide save lock only.
add_executable(EditorSaveCheckpointCoordinatorTest
  ${ALCEDO_TEST_ROOT}/app/editor_save_checkpoint_coordinator_test.cpp)
target_include_directories(EditorSaveCheckpointCoordinatorTest
  PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(EditorSaveCheckpointCoordinatorTest
  EditorSaveCheckpointCoordinator GTest::gtest_main)
gtest_discover_tests(EditorSaveCheckpointCoordinatorTest
  TEST_PREFIX "EditorSaveCheckpointCoordinatorTest."
  PROPERTIES LABELS "ci_core_flow;editor_session")
alcedo_register_test_target(EditorSaveCheckpointCoordinatorTest app ci_core)

# EditorSaveCheckpointService owns save work (task, journal
# commit, materialization). Focused unit tests with fake ports.
add_executable(EditorSaveCheckpointServiceTest ${ALCEDO_TEST_ROOT}/app/editor_save_checkpoint_service_test.cpp)
target_include_directories(EditorSaveCheckpointServiceTest
  PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(EditorSaveCheckpointServiceTest
  EditorSessionTestSupport EditorSaveCheckpointService GTest::gtest_main)
gtest_discover_tests(EditorSaveCheckpointServiceTest TEST_PREFIX "EditorSaveCheckpointServiceTest."
  PROPERTIES LABELS "ci_core_flow;editor_session")
alcedo_register_test_target(EditorSaveCheckpointServiceTest app ci_core)

# EditorSessionLifecycle owns state, identity, guards, and
# error. Focused unit tests with fake ports.
add_executable(EditorSessionLifecycleTest ${ALCEDO_TEST_ROOT}/app/editor_session_lifecycle_test.cpp)
target_include_directories(EditorSessionLifecycleTest
  PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(EditorSessionLifecycleTest EditorSessionLifecycle GTest::gtest_main
  xxHash::xxhash)
gtest_discover_tests(EditorSessionLifecycleTest TEST_PREFIX "EditorSessionLifecycleTest."
  PROPERTIES LABELS "ci_core_flow;editor_session")
alcedo_register_test_target(EditorSessionLifecycleTest app ci_core)

# EditorSessionNavigationController owns pending A-to-B/
# close actions. Focused unit tests with fake ports and a real save service.
add_executable(EditorSessionNavigationControllerTest
    ${ALCEDO_TEST_ROOT}/app/editor_session_navigation_controller_test.cpp)
target_include_directories(EditorSessionNavigationControllerTest
  PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(EditorSessionNavigationControllerTest
    EditorSessionTestSupport
    EditorSessionNavigationController EditorSaveCheckpointService EditorSessionLifecycle
    GTest::gtest_main)
gtest_discover_tests(EditorSessionNavigationControllerTest
    TEST_PREFIX "EditorSessionNavigationControllerTest."
    PROPERTIES LABELS "ci_core_flow;editor_session")
alcedo_register_test_target(EditorSessionNavigationControllerTest app ci_core)

# EditorSessionRenderController owns render/first-frame
# state. Focused unit tests with a real coordinator and bootstrap scheduler.
add_executable(EditorSessionRenderControllerTest ${ALCEDO_TEST_ROOT}/app/editor_session_render_controller_test.cpp)
target_include_directories(EditorSessionRenderControllerTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(EditorSessionRenderControllerTest
    EditorSessionRenderController EditorSessionLifecycle EditorSessionService
    EditorSessionCommandQueue GTest::gtest_main)
gtest_discover_tests(EditorSessionRenderControllerTest
    TEST_PREFIX "EditorSessionRenderControllerTest."
    PROPERTIES LABELS "ci_core_flow;editor_session")
alcedo_register_test_target(EditorSessionRenderControllerTest app ci_core)

# EditorSessionEditController owns adjustment/history
# operations. Focused unit tests with fake ports.
add_executable(EditorSessionEditControllerTest ${ALCEDO_TEST_ROOT}/app/editor_session_edit_controller_test.cpp)
target_include_directories(EditorSessionEditControllerTest
  PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(EditorSessionEditControllerTest
    EditorSessionEditController EditorSessionLifecycle PipelineHistory EditorAdjustmentPipeline
    GTest::gtest_main)
gtest_discover_tests(EditorSessionEditControllerTest
    TEST_PREFIX "EditorSessionEditControllerTest."
    PROPERTIES LABELS "ci_core_flow;editor_session")
alcedo_register_test_target(EditorSessionEditControllerTest app ci_core)

# EditorSessionService facade routing tests. Limited to
# routing and externally visible result ordering; component behavior belongs in
# the five module test targets above.
add_executable(EditorPendingInputTest ${ALCEDO_TEST_ROOT}/app/editor_pending_input_test.cpp)
target_include_directories(EditorPendingInputTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(EditorPendingInputTest PRIVATE EditorPendingInput GTest::gtest_main)
gtest_discover_tests(EditorPendingInputTest TEST_PREFIX "EditorPendingInputTest."
    PROPERTIES LABELS "ci_core_flow;editor_session")
alcedo_register_test_target(EditorPendingInputTest app ci_core)

add_executable(EditorPendingInputSessionTest
    ${ALCEDO_TEST_ROOT}/app/editor_pending_input_session_test.cpp)
target_include_directories(EditorPendingInputSessionTest
    PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(EditorPendingInputSessionTest
    PRIVATE EditorSessionService EditorSessionCommandQueue xxHash JSON
            ${ALCEDO_TEST_OPENCV_MIN_DEPS} GTest::gtest_main)
gtest_discover_tests(EditorPendingInputSessionTest
    TEST_PREFIX "EditorPendingInputSessionTest."
    PROPERTIES LABELS "ci_core_flow;editor_session")
alcedo_register_test_target(EditorPendingInputSessionTest app ci_core)

add_executable(EditorInteractivePacingTest
    ${ALCEDO_TEST_ROOT}/app/editor_interactive_pacing_test.cpp)
target_include_directories(EditorInteractivePacingTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(EditorInteractivePacingTest PRIVATE GTest::gtest_main)
gtest_discover_tests(EditorInteractivePacingTest TEST_PREFIX "EditorInteractivePacingTest."
    PROPERTIES LABELS "ci_core_flow;editor_session")
alcedo_register_test_target(EditorInteractivePacingTest app ci_core)

add_executable(EditorSerialFrameAdmissionTest
    ${ALCEDO_TEST_ROOT}/app/editor_serial_frame_admission_test.cpp)
target_include_directories(EditorSerialFrameAdmissionTest
    PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(EditorSerialFrameAdmissionTest
    PRIVATE EditorSerialFrameAdmission GTest::gtest_main)
gtest_discover_tests(EditorSerialFrameAdmissionTest
    TEST_PREFIX "EditorSerialFrameAdmissionTest."
    PROPERTIES LABELS "ci_core_flow;editor_session")
alcedo_register_test_target(EditorSerialFrameAdmissionTest app ci_core)

add_executable(EditorSerialFrameConsumptionTest
    ${ALCEDO_TEST_ROOT}/app/editor_serial_frame_consumption_test.cpp)
target_include_directories(EditorSerialFrameConsumptionTest
    PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(EditorSerialFrameConsumptionTest
    PRIVATE EditorSessionService EditorSessionCommandQueue xxHash JSON
            ${ALCEDO_TEST_OPENCV_MIN_DEPS} GTest::gtest_main)
gtest_discover_tests(EditorSerialFrameConsumptionTest
    TEST_PREFIX "EditorSerialFrameConsumptionTest."
    PROPERTIES LABELS "ci_core_flow;editor_session")
alcedo_register_test_target(EditorSerialFrameConsumptionTest app ci_core)

add_executable(EditorSessionServiceFacadeTest ${ALCEDO_TEST_ROOT}/app/editor_session_service_facade_test.cpp)
target_include_directories(EditorSessionServiceFacadeTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(EditorSessionServiceFacadeTest
    EditorSessionService JSON xxHash ${ALCEDO_TEST_OPENCV_MIN_DEPS} GTest::gtest_main)
gtest_discover_tests(EditorSessionServiceFacadeTest
    TEST_PREFIX "EditorSessionServiceFacadeTest."
    PROPERTIES LABELS "ci_core_flow;editor_session")
alcedo_register_test_target(EditorSessionServiceFacadeTest app ci_core)

# CQ0: editor-session command-queue baseline (failing-evidence) tests. Drives
# the real EditorSessionService facade through controllable ports and the real
# EditorRenderCoordinator. The shared support header is header-only.
add_executable(EditorSessionCommandQueueBaselineTest
    ${ALCEDO_TEST_ROOT}/app/editor_session_command_queue_baseline_test.cpp)
target_include_directories(EditorSessionCommandQueueBaselineTest
    PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(EditorSessionCommandQueueBaselineTest
    EditorSessionService xxHash JSON ${ALCEDO_TEST_OPENCV_MIN_DEPS} GTest::gtest_main)
gtest_discover_tests(EditorSessionCommandQueueBaselineTest
    TEST_PREFIX "EditorSessionCommandQueueBaselineTest."
    PROPERTIES LABELS "editor_session")
alcedo_register_test_target(EditorSessionCommandQueueBaselineTest app)

add_executable(EditorSessionNodeCommandTest
    ${ALCEDO_TEST_ROOT}/app/editor_session_node_command_test.cpp)
target_include_directories(EditorSessionNodeCommandTest
    PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(EditorSessionNodeCommandTest
    EditorSessionService EditGraph xxHash JSON ${ALCEDO_TEST_OPENCV_MIN_DEPS} GTest::gtest_main)
gtest_discover_tests(EditorSessionNodeCommandTest
    TEST_PREFIX "EditorSessionNodeCommandTest."
    PROPERTIES LABELS "editor_session;quickqanava")
alcedo_register_test_target(EditorSessionNodeCommandTest app)

# CQ3: action-admission policy, operation leases, scoped request-id correlation.
add_executable(EditorSessionActionPolicyCq3Test
    ${ALCEDO_TEST_ROOT}/app/editor_session_action_policy_cq3_test.cpp)
target_include_directories(EditorSessionActionPolicyCq3Test
    PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(EditorSessionActionPolicyCq3Test
    EditorSessionService EditorActionPolicy xxHash JSON ${ALCEDO_TEST_OPENCV_MIN_DEPS}
    GTest::gtest_main)
gtest_discover_tests(EditorSessionActionPolicyCq3Test
    TEST_PREFIX "EditorSessionActionPolicyCq3Test."
    PROPERTIES LABELS "editor_session")
alcedo_register_test_target(EditorSessionActionPolicyCq3Test app)

# CQ5: remove transitional paths and qualify the production command sequence.
add_executable(EditorSessionCq5QualificationTest
    ${ALCEDO_TEST_ROOT}/app/editor_session_cq5_qualification_test.cpp)
target_include_directories(EditorSessionCq5QualificationTest
    PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(EditorSessionCq5QualificationTest
    EditorSessionService EditorSaveCheckpointService xxHash JSON
    ${ALCEDO_TEST_OPENCV_MIN_DEPS} GTest::gtest_main)
gtest_discover_tests(EditorSessionCq5QualificationTest
    TEST_PREFIX "EditorSessionCq5QualificationTest."
    PROPERTIES LABELS "editor_session")
alcedo_register_test_target(EditorSessionCq5QualificationTest app)

add_executable(EditorSessionControllerPhase5ATest
    ${ALCEDO_TEST_ROOT}/ui/editor_session_controller_phase5a_test.cpp
)
target_include_directories(EditorSessionControllerPhase5ATest
  PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_compile_definitions(EditorSessionControllerPhase5ATest PRIVATE
  ALCEDO_REPO_ROOT="${CMAKE_SOURCE_DIR}")
target_link_libraries(EditorSessionControllerPhase5ATest
  PRIVATE
    AlcedoInProcessTestMain
    AlbumBackendLib
    EditorSessionService
    GTest::gtest
    Qt6::Core
    Qt6::Gui
    Qt6::Qml
    Qt6::Quick
    Qt6::Widgets
)
gtest_discover_tests(EditorSessionControllerPhase5ATest
  TEST_PREFIX "EditorSessionControllerPhase5ATest."
  PROPERTIES LABELS "ci_core_flow")
alcedo_register_test_target(EditorSessionControllerPhase5ATest app ci_core)

# Phase 7A R4: focused history-operation correlator (no full session graph).
add_executable(EditorHistoryOperationPublisherTest
    ${ALCEDO_TEST_ROOT}/ui/editor_history_operation_publisher_test.cpp
    ${CMAKE_SOURCE_DIR}/alcedo_studio/src/ui/alcedo_main/album_backend/editor_history_operation_publisher.cpp
)
target_include_directories(EditorHistoryOperationPublisherTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(EditorHistoryOperationPublisherTest
  PRIVATE
    AlcedoInProcessTestMain
    GTest::gtest
    Qt6::Core
)
gtest_discover_tests(EditorHistoryOperationPublisherTest
  TEST_PREFIX "EditorHistoryOperationPublisherTest."
  PROPERTIES LABELS "ci_core_flow;editor_history")
alcedo_register_test_target(EditorHistoryOperationPublisherTest app ci_core)

add_executable(ProjectServiceTest ${ALCEDO_TEST_ROOT}/app/project_service_test.cpp)
target_include_directories(ProjectServiceTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(ProjectServiceTest StorageInvariantsTestSupport ProjectService GTest::gtest_main)
gtest_discover_tests(ProjectServiceTest TEST_PREFIX "ProjectServiceTest."
  PROPERTIES LABELS "ci_core_flow")
alcedo_register_test_target(ProjectServiceTest app ci_core)

add_executable(ProjectRecoveryProcessFixture ${ALCEDO_TEST_ROOT}/app/project_recovery_process_main.cpp)
target_include_directories(ProjectRecoveryProcessFixture PRIVATE ${ALCEDO_INCLUDE_DIR})
target_link_libraries(ProjectRecoveryProcessFixture PRIVATE ProjectRecoveryOpen Qt6::Core)
alcedo_register_test_target(ProjectRecoveryProcessFixture app)

add_executable(ProjectRecoveryStoreTest ${ALCEDO_TEST_ROOT}/app/project_recovery_store_test.cpp)
target_compile_definitions(ProjectRecoveryStoreTest PRIVATE
  ALCEDO_PROJECT_RECOVERY_PROCESS_PATH="$<TARGET_FILE:ProjectRecoveryProcessFixture>")
add_dependencies(ProjectRecoveryStoreTest ProjectRecoveryProcessFixture)
target_include_directories(ProjectRecoveryStoreTest PRIVATE ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(ProjectRecoveryStoreTest PRIVATE ProjectRecoveryOpen GTest::gtest_main)
gtest_discover_tests(ProjectRecoveryStoreTest TEST_PREFIX "ProjectRecoveryStoreTest."
  PROPERTIES LABELS "ci_core_flow")
alcedo_register_test_target(ProjectRecoveryStoreTest app ci_core)

add_executable(ProjectPackageBackendTest ${ALCEDO_TEST_ROOT}/app/project_package_backend_test.cpp)
target_include_directories(ProjectPackageBackendTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(ProjectPackageBackendTest ProjectService GTest::gtest_main)
gtest_discover_tests(ProjectPackageBackendTest TEST_PREFIX "ProjectPackageBackendTest."
  PROPERTIES LABELS "ci_core_flow")
alcedo_register_test_target(ProjectPackageBackendTest app ci_core)

add_executable(ProjectPackageWriterTest ${ALCEDO_TEST_ROOT}/app/project_package_writer_test.cpp)
target_include_directories(ProjectPackageWriterTest PRIVATE ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(ProjectPackageWriterTest PRIVATE ProjectService GTest::gtest_main)
gtest_discover_tests(ProjectPackageWriterTest TEST_PREFIX "ProjectPackageWriterTest."
  PROPERTIES LABELS "ci_core_flow")
alcedo_register_test_target(ProjectPackageWriterTest app ci_core)

add_executable(AiSidecarFakeRuntime ${ALCEDO_TEST_ROOT}/app/ai_sidecar_fake_runtime_main.cpp)
alcedo_register_test_target(AiSidecarFakeRuntime app)

add_executable(AiSidecarRuntimeServiceTest ${ALCEDO_TEST_ROOT}/app/ai_sidecar_runtime_service_test.cpp)
target_include_directories(AiSidecarRuntimeServiceTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_compile_definitions(AiSidecarRuntimeServiceTest PRIVATE
  ALCEDO_AI_SIDECAR_FAKE_RUNTIME_PATH="$<TARGET_FILE:AiSidecarFakeRuntime>")
target_link_libraries(AiSidecarRuntimeServiceTest AiSidecarRuntimeService ProjectService AppDiagnostics
  GTest::gtest)
add_dependencies(AiSidecarRuntimeServiceTest AiSidecarFakeRuntime)
gtest_discover_tests(AiSidecarRuntimeServiceTest TEST_PREFIX "AiSidecarRuntimeServiceTest."
  PROPERTIES LABELS "ci_core_flow")
alcedo_register_test_target(AiSidecarRuntimeServiceTest app ci_core)

# SM3.A: AI Mask segmentation client (in-process gRPC server) and tool lifecycle service.
add_executable(SegmentationClientTest ${ALCEDO_TEST_ROOT}/app/segmentation_client_test.cpp)
target_include_directories(SegmentationClientTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(SegmentationClientTest SidecarClient AiProto GTest::gtest_main)
gtest_discover_tests(SegmentationClientTest TEST_PREFIX "SegmentationClientTest."
  PROPERTIES LABELS "ci_core_flow")
alcedo_register_test_target(SegmentationClientTest app ci_core)

add_executable(AiMaskSegmentationServiceTest
  ${ALCEDO_TEST_ROOT}/app/ai_mask_segmentation_service_test.cpp)
target_include_directories(AiMaskSegmentationServiceTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(AiMaskSegmentationServiceTest AiMaskSegmentationService GTest::gtest_main)
gtest_discover_tests(AiMaskSegmentationServiceTest TEST_PREFIX "AiMaskSegmentationServiceTest."
  PROPERTIES LABELS "ci_core_flow")
alcedo_register_test_target(AiMaskSegmentationServiceTest app ci_core)

# SM5.2: AI Mask edit session (session history, model outputs, composition, commit payload).
add_executable(AiMaskEditSessionTest ${ALCEDO_TEST_ROOT}/app/ai_mask_edit_session_test.cpp)
target_include_directories(AiMaskEditSessionTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(AiMaskEditSessionTest AiMaskEditSession opencv_core opencv_imgproc
  GTest::gtest_main)
gtest_discover_tests(AiMaskEditSessionTest TEST_PREFIX "AiMaskEditSessionTest."
  PROPERTIES LABELS "ci_core_flow")
alcedo_register_test_target(AiMaskEditSessionTest app ci_core)

# Saved AI key page: stored provider profiles and the deletion of their saved credentials.
add_executable(AiProviderProfileTest ${ALCEDO_TEST_ROOT}/app/ai_provider_profile_test.cpp)
target_include_directories(AiProviderProfileTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(AiProviderProfileTest AiProviderProfile AiCredentialStore GTest::gtest_main)
gtest_discover_tests(AiProviderProfileTest TEST_PREFIX "AiProviderProfileTest."
  PROPERTIES LABELS "ci_core_flow")
alcedo_register_test_target(AiProviderProfileTest app ci_core)

add_executable(AiCredentialStoreTest ${ALCEDO_TEST_ROOT}/app/ai_credential_store_test.cpp)
target_include_directories(AiCredentialStoreTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(AiCredentialStoreTest AiCredentialStore GTest::gtest_main)
gtest_discover_tests(AiCredentialStoreTest TEST_PREFIX "AiCredentialStoreTest."
  PROPERTIES LABELS "ci_core_flow")
alcedo_register_test_target(AiCredentialStoreTest app ci_core)

add_executable(SemanticGrpcDependencyLinkTest ${ALCEDO_TEST_ROOT}/app/semantic_grpc_dependency_link_test.cpp)
target_include_directories(SemanticGrpcDependencyLinkTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(SemanticGrpcDependencyLinkTest
  puerhlab::grpc++
  puerhlab::protobuf
  GTest::gtest_main)
gtest_discover_tests(SemanticGrpcDependencyLinkTest TEST_PREFIX "SemanticGrpcDependencyLinkTest."
  PROPERTIES LABELS "ci_core_flow")
alcedo_register_test_target(SemanticGrpcDependencyLinkTest app ci_core)

add_executable(SemanticGenerationServiceTest ${ALCEDO_TEST_ROOT}/app/semantic_generation_service_test.cpp)
target_include_directories(SemanticGenerationServiceTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(SemanticGenerationServiceTest
  SemanticGenerationService
  ProjectService
  ImportService
  DuckDB
  GTest::gtest_main)
gtest_discover_tests(SemanticGenerationServiceTest TEST_PREFIX "SemanticGenerationServiceTest."
  PROPERTIES LABELS "ci_raw_flow")
alcedo_register_test_target(SemanticGenerationServiceTest app ci_raw)

add_executable(ThumbnailServiceTest ${ALCEDO_TEST_ROOT}/app/thumbnail_service_test.cpp)
target_include_directories(ThumbnailServiceTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(ThumbnailServiceTest ThumbnailService ProjectService ImportService
  OpenImageIO::OpenImageIO GTest::gtest_main)
gtest_discover_tests(ThumbnailServiceTest TEST_PREFIX "ThumbnailServiceTest.")

alcedo_register_test_target(ThumbnailServiceTest app)

add_executable(MaskThumbnailServiceTest ${ALCEDO_TEST_ROOT}/app/mask_thumbnail_service_test.cpp)
target_include_directories(MaskThumbnailServiceTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(MaskThumbnailServiceTest PRIVATE MaskThumbnailService GTest::gtest_main
    Qt6::Gui)
gtest_discover_tests(MaskThumbnailServiceTest TEST_PREFIX "MaskThumbnailServiceTest."
    PROPERTIES LABELS "ci_core_flow")
alcedo_register_test_target(MaskThumbnailServiceTest app ci_core)

# Executor ownership refactor P7: thumbnails, semantic inputs, and export render on their own executors
# and leave the editor executor, its working document, and storage unchanged.
add_executable(BackgroundRenderIsolationTest ${ALCEDO_TEST_ROOT}/app/background_render_isolation_test.cpp)
target_include_directories(BackgroundRenderIsolationTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(BackgroundRenderIsolationTest ThumbnailService SemanticInputImageService
  ExportService ProjectService
  ImportService EditorWorkingDocument GTest::gtest_main ImageWriter ${ALCEDO_TEST_OPENCV_MIN_DEPS})
gtest_discover_tests(BackgroundRenderIsolationTest TEST_PREFIX "BackgroundRenderIsolationTest.")
alcedo_register_test_target(BackgroundRenderIsolationTest app)

# Executor ownership refactor P0: isolation requirements between the editor, one-shot renders,
# and export. DISABLED_ tests name the phase that enables them.
add_executable(ExecutorIsolationTest ${ALCEDO_TEST_ROOT}/app/executor_isolation_test.cpp)
target_include_directories(ExecutorIsolationTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(ExecutorIsolationTest ExportService ProjectService ImportService
  EditorWorkingDocument GTest::gtest_main ImageWriter ${ALCEDO_TEST_OPENCV_MIN_DEPS})
gtest_discover_tests(ExecutorIsolationTest TEST_PREFIX "ExecutorIsolationTest.")
alcedo_register_test_target(ExecutorIsolationTest app)

# Executor ownership refactor P4: thumbnails and analysis render committed snapshots on their own
# batch executors, never on the editor's executor or behind its render lock.
add_executable(ThumbnailCommittedRenderTest ${ALCEDO_TEST_ROOT}/app/thumbnail_committed_render_test.cpp)
target_include_directories(ThumbnailCommittedRenderTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(ThumbnailCommittedRenderTest ThumbnailService SemanticInputImageService
  ProjectService ImportService EditorWorkingDocument BrowserPreviewImage AdjustmentTransferService
  EditorPipelineCommandService GTest::gtest_main ${ALCEDO_TEST_OPENCV_MIN_DEPS})
gtest_discover_tests(ThumbnailCommittedRenderTest TEST_PREFIX "ThumbnailCommittedRenderTest.")
alcedo_register_test_target(ThumbnailCommittedRenderTest app)

add_executable(ExecutorSnapshotRenderTest ${ALCEDO_TEST_ROOT}/app/executor_snapshot_render_test.cpp)
target_include_directories(ExecutorSnapshotRenderTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(ExecutorSnapshotRenderTest ExportService ProjectService ImportService
  GTest::gtest_main ${ALCEDO_TEST_OPENCV_MIN_DEPS})
gtest_discover_tests(ExecutorSnapshotRenderTest TEST_PREFIX "ExecutorSnapshotRenderTest.")
alcedo_register_test_target(ExecutorSnapshotRenderTest app)

# Executor ownership refactor P5: export, import, Copy, and Paste to library images load no
# PipelineGuard and construct no executor outside the owning service.
add_executable(LibraryHistoryAndExportTest ${ALCEDO_TEST_ROOT}/app/library_history_and_export_test.cpp)
target_include_directories(LibraryHistoryAndExportTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(LibraryHistoryAndExportTest StorageInvariantsTestSupport ExportService ProjectService ImportService ImageWriter
  GTest::gtest_main ${ALCEDO_TEST_OPENCV_MIN_DEPS})
gtest_discover_tests(LibraryHistoryAndExportTest TEST_PREFIX "LibraryHistoryAndExportTest.")
alcedo_register_test_target(LibraryHistoryAndExportTest app)

# LUT color encodings (lut_color_encoding_plan.md, L4): the stored non-default encodings reach the
# editor preview, the thumbnail and the export alike.
add_executable(LutEncodingRenderPathsTest ${ALCEDO_TEST_ROOT}/app/lut_encoding_render_paths_test.cpp)
target_include_directories(LutEncodingRenderPathsTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(LutEncodingRenderPathsTest ExportService ThumbnailService ProjectService
  ImportService EditorWorkingDocument GTest::gtest_main ${ALCEDO_TEST_OPENCV_MIN_DEPS})
gtest_discover_tests(LutEncodingRenderPathsTest TEST_PREFIX "LutEncodingRenderPathsTest.")
alcedo_register_test_target(LutEncodingRenderPathsTest app)

add_executable(ThumbnailDiskCacheServiceTest ${ALCEDO_TEST_ROOT}/app/thumbnail_disk_cache_service_test.cpp)
target_include_directories(ThumbnailDiskCacheServiceTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(ThumbnailDiskCacheServiceTest ThumbnailDiskCacheService GTest::gtest_main)
gtest_discover_tests(ThumbnailDiskCacheServiceTest TEST_PREFIX "ThumbnailDiskCacheServiceTest.")
alcedo_register_test_target(ThumbnailDiskCacheServiceTest app)

add_executable(ExportServiceTest ${ALCEDO_TEST_ROOT}/app/export_service_test.cpp)
target_include_directories(ExportServiceTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(ExportServiceTest StorageInvariantsTestSupport ExportService ProjectService ImportService GTest::gtest_main ImageWriter ${ALCEDO_TEST_OPENCV_MIN_DEPS})
target_compile_definitions(ExportServiceTest PRIVATE
  ALCEDO_RASTER_FIXTURE_DIR="${ALCEDO_TEST_ROOT}/resources/raster")
gtest_discover_tests(ExportServiceTest TEST_PREFIX "ExportServiceTest.")

alcedo_register_test_target(ExportServiceTest app)

add_executable(ExportRecipeTest ${ALCEDO_TEST_ROOT}/app/export_recipe_test.cpp)
target_include_directories(ExportRecipeTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(ExportRecipeTest PRIVATE ExportRecipe GTest::gtest_main)
gtest_discover_tests(ExportRecipeTest TEST_PREFIX "ExportRecipeTest."
  PROPERTIES LABELS "ci_core_flow")
alcedo_register_test_target(ExportRecipeTest app ci_core)

add_executable(HsResearchExportTool ${ALCEDO_TEST_ROOT}/app/hs_research_export_tool.cpp)
target_include_directories(HsResearchExportTool PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(HsResearchExportTool PRIVATE ExportService ProjectService ImportService ImageWriter AdjustmentTransferService ${ALCEDO_TEST_OPENCV_MIN_DEPS})
alcedo_register_test_target(HsResearchExportTool app)

add_executable(ThumbnailAlbumQtDemo ${ALCEDO_TEST_ROOT}/app/thumbnail_album_qt_demo.cpp)
target_include_directories(ThumbnailAlbumQtDemo PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(ThumbnailAlbumQtDemo PRIVATE ThumbnailService ProjectService ImportService Qt6::Widgets SleeveFilterService)
target_compile_definitions(ThumbnailAlbumQtDemo PRIVATE ALCEDO_SOURCE_DIR="${CMAKE_SOURCE_DIR}")

set(ALCEDO_DEMO_FONT_SRC "${ALCEDO_SRC_DIR}/config/fonts/main_IBM.ttf")
add_custom_command(TARGET ThumbnailAlbumQtDemo POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:ThumbnailAlbumQtDemo>/fonts"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${ALCEDO_DEMO_FONT_SRC}" "$<TARGET_FILE_DIR:ThumbnailAlbumQtDemo>/fonts/main_IBM.ttf"
  VERBATIM
)
alcedo_register_test_target(ThumbnailAlbumQtDemo app)

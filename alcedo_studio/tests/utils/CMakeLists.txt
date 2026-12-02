# Utility test target ownership.
include("${ALCEDO_TEST_ROOT}/cmake/AlcedoTestRegistration.cmake")

add_executable(CudaDriverRequirementsTest
    ${ALCEDO_TEST_ROOT}/utils/cuda_driver_requirements_test.cpp
    ${ALCEDO_SRC_DIR}/utils/cuda/cuda_driver_requirements.cpp
)
target_include_directories(CudaDriverRequirementsTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(CudaDriverRequirementsTest PRIVATE GTest::gtest_main)
gtest_discover_tests(CudaDriverRequirementsTest TEST_PREFIX "CudaDriverRequirementsTest.")
alcedo_register_test_target(CudaDriverRequirementsTest core)

# The error record of a backend error and the rule that selects its display position (#1299).
add_executable(ErrorRecordTest ${ALCEDO_TEST_ROOT}/utils/error_record_test.cpp)
target_include_directories(ErrorRecordTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(ErrorRecordTest PRIVATE ErrorRecord GTest::gtest_main)
gtest_discover_tests(ErrorRecordTest TEST_PREFIX "ErrorRecordTest.")
alcedo_register_test_target(ErrorRecordTest core)

# Qt-free logging interface (#822): compile-time floor, enabled flags, one handler call per line.
add_executable(AlcedoLogTest
    ${ALCEDO_TEST_ROOT}/utils/alcedo_log_test.cpp
    ${ALCEDO_TEST_ROOT}/utils/alcedo_log_release_floor_test.cpp)
target_include_directories(AlcedoLogTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(AlcedoLogTest PRIVATE AlcedoLog GTest::gtest_main)
gtest_discover_tests(AlcedoLogTest TEST_PREFIX "AlcedoLogTest."
  PROPERTIES LABELS "ci_core_flow;editor_logging")
alcedo_register_test_target(AlcedoLogTest core ci_core)

# Phase 7A R0/R1: presentation logging policy (disabled-by-default present
# category, buffered info/debug writes, immediate warning/critical/fatal flush).
# #822: messages of the Qt-free interface reach the log file through the Qt categories.
add_executable(EditorAppLoggingTest
    ${ALCEDO_TEST_ROOT}/utils/editor_app_logging_test.cpp
    ${ALCEDO_SRC_DIR}/utils/diagnostics/app_logging.cpp)
target_include_directories(EditorAppLoggingTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(EditorAppLoggingTest PRIVATE GTest::gtest_main Qt6::Core AlcedoLog)
gtest_discover_tests(EditorAppLoggingTest TEST_PREFIX "EditorAppLoggingTest."
  PROPERTIES LABELS "ci_core_flow;editor_logging")
alcedo_register_test_target(EditorAppLoggingTest core)

add_executable(PreviewPerformanceTest
    ${ALCEDO_TEST_ROOT}/utils/preview_performance_test.cpp)
target_include_directories(PreviewPerformanceTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(PreviewPerformanceTest
    PRIVATE PreviewPerformance EditorPendingInput GTest::gtest_main)
gtest_discover_tests(PreviewPerformanceTest TEST_PREFIX "PreviewPerformanceTest."
  PROPERTIES LABELS "ci_core_flow;preview_performance")
alcedo_register_test_target(PreviewPerformanceTest core)

add_executable(LutMetadataTest ${ALCEDO_TEST_ROOT}/utils/lut_metadata_test.cpp)
target_include_directories(LutMetadataTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_compile_definitions(LutMetadataTest PRIVATE
  ALCEDO_LUT_METADATA_FIXTURE_DIR="${ALCEDO_TEST_ROOT}/resources/lut_metadata")
target_link_libraries(LutMetadataTest PRIVATE LutMetadata JSON GTest::gtest_main)
gtest_discover_tests(LutMetadataTest TEST_PREFIX "LutMetadataTest."
  PROPERTIES LABELS "ci_core_flow")
alcedo_register_test_target(LutMetadataTest core ci_core)

# Mounted folder source file utilities (mounted_folder_plan.md, MF2): fingerprint, volume
# identity, and directory listing on real temporary directories.
add_executable(SourceFileUtilsTest
    ${ALCEDO_TEST_ROOT}/utils/source_file_fingerprint_test.cpp
    ${ALCEDO_TEST_ROOT}/utils/mount_directory_listing_test.cpp
    ${ALCEDO_TEST_ROOT}/utils/volume_identity_test.cpp)
target_include_directories(SourceFileUtilsTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(SourceFileUtilsTest PRIVATE SourceFileUtils GTest::gtest_main)
gtest_discover_tests(SourceFileUtilsTest PROPERTIES LABELS "ci_core_flow;mounted_folder")
alcedo_register_test_target(SourceFileUtilsTest core ci_core)

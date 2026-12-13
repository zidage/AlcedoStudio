# Image domain test target ownership.
include("${ALCEDO_TEST_ROOT}/cmake/AlcedoTestRegistration.cmake")

add_executable(MetadataExtractorTest ${ALCEDO_TEST_ROOT}/image/metadata_extractor_test.cpp)
target_include_directories(MetadataExtractorTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(MetadataExtractorTest PRIVATE GTest::gtest_main Image EditGraph
    OpenImageIO::OpenImageIO)
target_compile_definitions(MetadataExtractorTest PRIVATE
    ALCEDO_RASTER_FIXTURE_DIR="${ALCEDO_TEST_ROOT}/resources/raster")
gtest_discover_tests(MetadataExtractorTest TEST_PREFIX "MetadataExtractorTest.")
alcedo_register_test_target(MetadataExtractorTest image)

# EXIF and XMP reader on synthetic TIFF, JPEG, PNG, RW2, RAF and CR3 files (#1443).
add_executable(FileMetadataTest ${ALCEDO_TEST_ROOT}/image/file_metadata_test.cpp)
target_include_directories(FileMetadataTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(FileMetadataTest PRIVATE GTest::gtest_main Image
    $<IF:$<TARGET_EXISTS:zlibstatic>,zlibstatic,ZLIB::ZLIB>)
gtest_discover_tests(FileMetadataTest TEST_PREFIX "FileMetadataTest."
  PROPERTIES LABELS "ci_core_flow;image")
alcedo_register_test_target(FileMetadataTest image ci_core)

add_executable(BatchImportDngMetadataTest ${ALCEDO_TEST_ROOT}/image/batch_import_dng_metadata_test.cpp)
target_include_directories(BatchImportDngMetadataTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(BatchImportDngMetadataTest PRIVATE GTest::gtest_main Image)
gtest_discover_tests(BatchImportDngMetadataTest TEST_PREFIX "BatchImportDngMetadataTest.")
alcedo_register_test_target(BatchImportDngMetadataTest image)

# Source color description of JPEG, PNG, TIFF and OpenEXR files (raster_image_input_plan.md).
add_executable(RasterColorDescriptionTest
  ${ALCEDO_TEST_ROOT}/image/raster_color_description_test.cpp)
target_include_directories(RasterColorDescriptionTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(RasterColorDescriptionTest PRIVATE GTest::gtest_main Image Sha256Digest)
target_compile_definitions(RasterColorDescriptionTest PRIVATE
  ALCEDO_RASTER_FIXTURE_DIR="${ALCEDO_TEST_ROOT}/resources/raster")
gtest_discover_tests(RasterColorDescriptionTest TEST_PREFIX "RasterColorDescriptionTest.")
alcedo_register_test_target(RasterColorDescriptionTest image)

# Runtime DNG profile cache: LRU eviction, sharing by fingerprint, reload after file change.
add_executable(DngColorProfileCacheTest ${ALCEDO_TEST_ROOT}/image/dng_color_profile_cache_test.cpp)
target_include_directories(DngColorProfileCacheTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(DngColorProfileCacheTest PRIVATE GTest::gtest_main Image)
gtest_discover_tests(DngColorProfileCacheTest TEST_PREFIX "DngColorProfileCacheTest."
  PROPERTIES LABELS "ci_core_flow;image")
alcedo_register_test_target(DngColorProfileCacheTest image ci_core)

# DCP file reader: synthetic DCP files from dcp_test_file_writer.hpp, no vendor profile bytes.
add_executable(DcpFileReaderTest ${ALCEDO_TEST_ROOT}/image/dcp_file_reader_test.cpp)
target_include_directories(DcpFileReaderTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(DcpFileReaderTest PRIVATE GTest::gtest_main Image)
gtest_discover_tests(DcpFileReaderTest TEST_PREFIX "DcpFileReaderTest."
  PROPERTIES LABELS "ci_core_flow;image")
alcedo_register_test_target(DcpFileReaderTest image ci_core)

# ProfileToneCurve spline, table, and baseline RGB tone against a port of the DNG SDK.
add_executable(DngToneCurveTest ${ALCEDO_TEST_ROOT}/image/dng_tone_curve_test.cpp)
target_include_directories(DngToneCurveTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(DngToneCurveTest PRIVATE GTest::gtest_main Image)
gtest_discover_tests(DngToneCurveTest TEST_PREFIX "DngToneCurveTest."
  PROPERTIES LABELS "ci_core_flow;image")
alcedo_register_test_target(DngToneCurveTest image ci_core)

# DCP library index, camera match, and loaded-profile cache over synthetic DCP files.
add_executable(DcpProfileLibraryTest ${ALCEDO_TEST_ROOT}/image/dcp_profile_library_test.cpp)
target_include_directories(DcpProfileLibraryTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(DcpProfileLibraryTest PRIVATE GTest::gtest_main Image)
gtest_discover_tests(DcpProfileLibraryTest TEST_PREFIX "DcpProfileLibraryTest."
  PROPERTIES LABELS "ci_core_flow;image")
alcedo_register_test_target(DcpProfileLibraryTest image ci_core)


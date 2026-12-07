# ==============================================================================
# Build-context roots (Phase 3A). Immutable for child manifests; set before any
# first-party test add_subdirectory. Legacy ALCEDO_*_DIR aliases keep existing
# path references stable until domain manifests adopt ALCEDO_TEST_ROOT.
# ==============================================================================
set(ALCEDO_TEST_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
set(ALCEDO_TEST_SUPPORT_ROOT "${ALCEDO_TEST_ROOT}/support")
set(ALCEDO_ROOT_DIR "${ALCEDO_TEST_ROOT}/..")
set(ALCEDO_SRC_DIR "${ALCEDO_ROOT_DIR}/src")
set(ALCEDO_INCLUDE_DIR "${ALCEDO_SRC_DIR}/include")
set(ALCEDO_TEST_DIR "${ALCEDO_TEST_ROOT}")

# Not used by now, but kept for future test cases
add_library(MemLeakDect INTERFACE leak_detector/memory_leak_detector.hpp)
target_link_libraries(MemLeakDect INTERFACE GTest::gtest_main)

set(ALCEDO_TEST_OPENCV_MIN_DEPS
    opencv_core
    opencv_imgproc
    opencv_imgcodecs
)

include(GoogleTest)
set(CMAKE_GTEST_DISCOVER_TESTS_DISCOVERY_MODE PRE_TEST)

option(ALCEDO_BUILD_TESTS_BY_DEFAULT
       "Build enabled test targets as part of the default all target." OFF)
option(ALCEDO_BUILD_CORE_TESTS "Enable small core/unit test category targets." ON)
option(ALCEDO_BUILD_IMAGE_TESTS "Enable image and ImageBuffer test category targets." ON)
option(ALCEDO_BUILD_IO_TESTS "Enable IO/export/metadata test category targets." ON)
option(ALCEDO_BUILD_RAW_TESTS "Enable RAW decode/processor test category targets." ON)
option(ALCEDO_BUILD_GPU_TESTS "Enable GPU backend test category targets." ON)
option(ALCEDO_BUILD_EDIT_TESTS "Enable edit operator and pipeline test category targets." ON)
option(ALCEDO_BUILD_UI_TESTS "Enable Qt/UI test category targets." ON)
option(ALCEDO_BUILD_APP_TESTS "Enable application service test category targets." ON)
option(ALCEDO_BUILD_STORAGE_TESTS "Enable storage/Sleeve test category targets." ON)
option(ALCEDO_BUILD_DEMO_TARGETS "Enable GUI/demo target category targets." OFF)
option(ALCEDO_BUILD_CI_TESTS "Enable the GitHub CI test targets (ci_core, ci_raw, ci_vulkan, ci_automation)." OFF)
option(ALCEDO_ENABLE_CUDA_IMAGE_GEOMETRY_OPS_TEST
       "Enable CudaImageGeometryOpsTest discovery and execution." ON)

add_custom_target(alcedo_tests_all)
add_custom_target(alcedo_tests_core)
add_custom_target(alcedo_tests_image)
add_custom_target(alcedo_tests_io)
add_custom_target(alcedo_tests_raw)
add_custom_target(alcedo_tests_gpu)
add_custom_target(alcedo_tests_edit)
add_custom_target(alcedo_tests_ui)
add_custom_target(alcedo_tests_app)
add_custom_target(alcedo_tests_storage)
add_custom_target(alcedo_tests_demos)
add_custom_target(alcedo_tests_ci_core)
add_custom_target(alcedo_tests_ci_raw)
add_custom_target(alcedo_tests_ci_vulkan)
add_custom_target(alcedo_tests_ci_automation)

include("${ALCEDO_TEST_ROOT}/cmake/AlcedoTestRegistration.cmake")

# Shared main() of the in-process Qt tests. It starts the Exiv2 XMP toolkit before any import or
# thumbnail worker reads metadata, as the GUI and headless hosts do, then creates the
# QCoreApplication. Test targets link this library instead of compiling ui/ui_test_main.cpp.
add_library(AlcedoInProcessTestMain OBJECT ${ALCEDO_TEST_ROOT}/ui/ui_test_main.cpp)
target_include_directories(AlcedoInProcessTestMain PRIVATE ${ALCEDO_INCLUDE_DIR})
target_link_libraries(AlcedoInProcessTestMain PUBLIC Exiv2 GTest::gtest Qt6::Core)

# Storage invariant check (#805): the rules that the rows of a project database keep after any
# sequence of production writes. Tests that write through production paths link this library and
# run the check after their writes.
add_library(StorageInvariantsTestSupport STATIC EXCLUDE_FROM_ALL
  ${ALCEDO_TEST_SUPPORT_ROOT}/storage_invariants.cpp)
target_include_directories(StorageInvariantsTestSupport
  PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(StorageInvariantsTestSupport PUBLIC Storage GTest::gtest)

# ==============================================================================
# Phase 3D test domain manifests
# ==============================================================================
add_subdirectory(utils)
add_subdirectory(color)
add_subdirectory(ui)
add_subdirectory(sleeve)
add_subdirectory(raw)
add_subdirectory(ml_ops)
add_subdirectory(ai_denoise)
add_subdirectory(io)
add_subdirectory(image)
add_subdirectory(edit)
add_subdirectory(cuda)
add_subdirectory(vulkan)
add_subdirectory(ci)
add_subdirectory(app)
add_subdirectory(automation)

# Category aggregate membership is registered via alcedo_register_test_target
# in each domain manifest. The root keeps infrastructure only.
#
# Windows lensfun/duckdb test runtime fixup is scheduled automatically when a
# domain includes AlcedoTestRegistration.cmake (or calls
# alcedo_register_test_target). Do not hand-roll POST_BUILD DLL copies in domain
# manifests — that opt-in pattern is why 0xC0000139 kept returning for new tests.


add_test(NAME PackagedNoticeSourcesContainQuickQanavaAndBezierClauses
    COMMAND ${CMAKE_COMMAND}
        -DALCEDO_SOURCE_DIR=${CMAKE_SOURCE_DIR}
        -P ${CMAKE_SOURCE_DIR}/scripts/cmake/check_quickqanava_legal_notices.cmake
)
set_tests_properties(PackagedNoticeSourcesContainQuickQanavaAndBezierClauses PROPERTIES
    LABELS "quickqanava;legal_notices"
)

# A CPU-only OpenCL ICD must never become an image-processing backend.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND ALCEDO_OPENCL_ENABLED)
    add_executable(OpenClGpuSelectionTest opencl/opencl_gpu_selection_test.cpp)
    target_include_directories(OpenClGpuSelectionTest PRIVATE ${ALCEDO_INCLUDE_DIR})
    target_link_libraries(OpenClGpuSelectionTest PRIVATE OpenClContext GTest::gtest_main)
    gtest_discover_tests(OpenClGpuSelectionTest TEST_PREFIX "OpenClGpuSelectionTest.")
    alcedo_register_test_target(OpenClGpuSelectionTest gpu)
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND ALCEDO_OPENCL_ENABLED)
    # Start a real GPU context without GL sharing so the production sink must upload host pixels.
    add_executable(MaskCoverageHostUploadTest ui/mask_coverage_presentation_test.cpp)
    target_include_directories(MaskCoverageHostUploadTest
        PRIVATE ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
    target_compile_definitions(MaskCoverageHostUploadTest
        PRIVATE ALCEDO_TEST_OPENCL_WITHOUT_GL_SHARING)
    target_link_libraries(MaskCoverageHostUploadTest PRIVATE
        EditorRhiViewport EditRuntimeOpenCl EditInput GTest::gtest
        Qt6::Core Qt6::Gui Qt6::GuiPrivate Qt6::OpenGL)
    gtest_discover_tests(MaskCoverageHostUploadTest
        TEST_PREFIX "MaskCoverageHostUploadTest."
        DISCOVERY_MODE PRE_TEST
        PROPERTIES ENVIRONMENT "ALCEDO_TEST_EDITOR_BACKEND=opencl")
    alcedo_register_test_target(MaskCoverageHostUploadTest gpu)
endif()

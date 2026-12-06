# Mini-Git history and save-capture test target ownership.
set(ALCEDO_TEST_EDIT_HISTORY_ROOT "${ALCEDO_TEST_ROOT}/edit/history")
include("${ALCEDO_TEST_ROOT}/cmake/AlcedoTestRegistration.cmake")

# WAL alignment / unique-history replay helpers (replaced production JournalFold).
add_executable(EditorMiniGitJournalFoldTest ${ALCEDO_TEST_ROOT}/edit/history/editor_mini_git_journal_fold_test.cpp)
target_include_directories(EditorMiniGitJournalFoldTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(EditorMiniGitJournalFoldTest
  PipelineHistory
  GTest::gtest_main)
gtest_discover_tests(EditorMiniGitJournalFoldTest TEST_PREFIX "EditorMiniGitJournalFoldTest."
  PROPERTIES LABELS "ci_core_flow;edit;history")
alcedo_register_test_target(EditorMiniGitJournalFoldTest edit)

# Phase 6C-5: commit writer DuckDB transaction tests with failure injection.
add_executable(EditorMiniGitCommitWriterTest ${ALCEDO_TEST_ROOT}/edit/history/editor_mini_git_commit_writer_test.cpp)
target_include_directories(EditorMiniGitCommitWriterTest
  PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(EditorMiniGitCommitWriterTest
  EditorSessionTestSupport
  EditorMiniGitCommitWriter
  EditorMiniGitMaterializer
  EditorSaveCheckpointCoordinator
  ProjectService
  PipelineHistory
  Storage
  GTest::gtest_main)
gtest_discover_tests(EditorMiniGitCommitWriterTest TEST_PREFIX "EditorMiniGitCommitWriterTest."
  PROPERTIES LABELS "ci_core_flow;edit;history;editor_history")
alcedo_register_test_target(EditorMiniGitCommitWriterTest edit)

# Journal recovery: fully-covered clear, contiguous suffix leave, broken isolate.
add_executable(EditorMiniGitJournalRecoveryTest ${ALCEDO_TEST_ROOT}/edit/history/editor_mini_git_journal_recovery_test.cpp)
target_include_directories(EditorMiniGitJournalRecoveryTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(EditorMiniGitJournalRecoveryTest
  EditorMiniGitJournalRecovery
  EditorMiniGitCommitWriter
  ProjectService
  PipelineHistory
  Storage
  GTest::gtest_main)
gtest_discover_tests(EditorMiniGitJournalRecoveryTest TEST_PREFIX "EditorMiniGitJournalRecoveryTest."
  PROPERTIES LABELS "ci_core_flow;edit;history")
alcedo_register_test_target(EditorMiniGitJournalRecoveryTest edit)

# Exact journal-range capture: sequence bounds, post-capture append survival, mismatch rejection.
add_executable(EditorSaveCheckpointCaptureTest
  ${ALCEDO_TEST_ROOT}/edit/history/editor_save_checkpoint_capture_test.cpp)
target_include_directories(EditorSaveCheckpointCaptureTest
  PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(EditorSaveCheckpointCaptureTest
  EditorSessionTestSupport
  EditorMiniGitMaterializer
  EditorSaveCheckpointCoordinator
  ProjectService
  PipelineHistory
  Storage
  GTest::gtest_main)
gtest_discover_tests(EditorSaveCheckpointCaptureTest TEST_PREFIX "EditorSaveCheckpointCaptureTest."
  PROPERTIES LABELS "ci_core_flow;edit;history;editor_history")
alcedo_register_test_target(EditorSaveCheckpointCaptureTest edit)

# Phase 6C-5: mini-Git save checkpoint materialization facade tests.
add_executable(EditorMiniGitMaterializerTest ${ALCEDO_TEST_ROOT}/edit/history/editor_mini_git_materializer_test.cpp)
target_include_directories(EditorMiniGitMaterializerTest
  PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(EditorMiniGitMaterializerTest
  EditorSessionTestSupport
  EditorMiniGitMaterializer
  EditorSaveCheckpointCoordinator
  ProjectService
  PipelineHistory
  Storage
  GTest::gtest_main)
gtest_discover_tests(EditorMiniGitMaterializerTest TEST_PREFIX "EditorMiniGitMaterializerTest."
  PROPERTIES LABELS "ci_core_flow;edit;history;editor_history")
alcedo_register_test_target(EditorMiniGitMaterializerTest edit)

# Local-tone constants and helpers in edit/runtime/local_tone_mapping.hpp that the DAG runtime
# uses.
# ACES 2.0 reference tables and host inverse against OpenColorIO 2.5.1 (raster input). Only test
# targets link OpenColorIO.
add_executable(Aces2InverseTest ${ALCEDO_TEST_ROOT}/edit/runtime/aces2_inverse_test.cpp)
target_include_directories(Aces2InverseTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(Aces2InverseTest PRIVATE GTest::gtest_main EditRuntimeDrt Image
  OpenColorIO::OpenColorIO)
gtest_discover_tests(Aces2InverseTest TEST_PREFIX "Aces2InverseTest."
  PROPERTIES LABELS "edit;runtime;color")
alcedo_register_test_target(Aces2InverseTest edit)

# OCIO ACES 2.0 reference forward and the forward/inverse pair against OpenColorIO 2.5.1 (LUT
# color encodings). Only test targets link OpenColorIO.
add_executable(Aces2ForwardTest ${ALCEDO_TEST_ROOT}/edit/runtime/aces2_forward_test.cpp)
target_include_directories(Aces2ForwardTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(Aces2ForwardTest PRIVATE GTest::gtest_main EditRuntimeDrt Image
  OpenColorIO::OpenColorIO)
gtest_discover_tests(Aces2ForwardTest TEST_PREFIX "Aces2ForwardTest."
  PROPERTIES LABELS "edit;runtime;color")
alcedo_register_test_target(Aces2ForwardTest edit)

# Profile tone curve: ACES 2.0 and OpenDRT neutral responses, inverse tables, the CIEDE2000
# measurement record (DCP profile tone curve study, phase T1), and the import of the curve into
# points of the RGB curve (#911).
add_executable(ProfileToneReferenceTest
  ${ALCEDO_TEST_ROOT}/edit/runtime/profile_tone_curve_import_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/runtime/profile_tone_reference_test.cpp)
target_include_directories(ProfileToneReferenceTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(ProfileToneReferenceTest PRIVATE GTest::gtest_main ProfileToneCurve EditRuntime Image)
gtest_discover_tests(ProfileToneReferenceTest TEST_PREFIX "ProfileToneReferenceTest."
  PROPERTIES LABELS "edit;runtime;color")
alcedo_register_test_target(ProfileToneReferenceTest edit ci_core)

# LMT composite table bake: identity LUTs, an OpenColorIO 2.5.1 conversion LUT, the R2 raster
# conversion, DOMAIN_MIN/MAX, bake accuracy and time (LUT color encodings, phase L3). Only test
# targets link OpenColorIO.
add_executable(LutBakeTest ${ALCEDO_TEST_ROOT}/edit/runtime/lut_bake_test.cpp)
target_include_directories(LutBakeTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(LutBakeTest PRIVATE GTest::gtest_main EditRuntime Image
  OpenColorIO::OpenColorIO)
gtest_discover_tests(LutBakeTest TEST_PREFIX "LutBakeTest."
  PROPERTIES LABELS "edit;runtime;color")
alcedo_register_test_target(LutBakeTest edit)

add_executable(LocalToneMappingConstantsMatchRuntimeTest
    ${ALCEDO_TEST_ROOT}/edit/runtime/local_tone_mapping_constants_test.cpp)
target_include_directories(LocalToneMappingConstantsMatchRuntimeTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(LocalToneMappingConstantsMatchRuntimeTest PRIVATE GTest::gtest_main)
gtest_discover_tests(LocalToneMappingConstantsMatchRuntimeTest
    TEST_PREFIX "LocalToneMappingConstantsMatchRuntimeTest.")
alcedo_register_test_target(LocalToneMappingConstantsMatchRuntimeTest edit)

# Editor scope histogram display heights: dominant-peak reference, square-root scale, empty bins.
add_executable(ScopeHistogramRenderDataTest
    ${ALCEDO_TEST_ROOT}/edit/runtime/scope_histogram_render_data_test.cpp)
target_include_directories(ScopeHistogramRenderDataTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(ScopeHistogramRenderDataTest PRIVATE GTest::gtest_main EditScope)
gtest_discover_tests(ScopeHistogramRenderDataTest TEST_PREFIX "ScopeHistogramRenderDataTest."
    PROPERTIES LABELS "edit;runtime;editor_scope")
alcedo_register_test_target(ScopeHistogramRenderDataTest edit)

# Color Grade Contrast: host reference math (OkLab lightness S curve) that the CUDA, Metal, and
# OpenCL grade tests compare against.
add_executable(OkLabContrastReferenceTest
    ${ALCEDO_TEST_ROOT}/edit/runtime/oklab_contrast_reference_test.cpp)
target_link_libraries(OkLabContrastReferenceTest PRIVATE GTest::gtest_main)
gtest_discover_tests(OkLabContrastReferenceTest TEST_PREFIX "OkLabContrastReferenceTest."
    PROPERTIES LABELS "ci_core_flow;edit;runtime")
alcedo_register_test_target(OkLabContrastReferenceTest edit)

# Color Grade Whites and Blacks: host reference math (3-stop tone zones from grey) that the CUDA,
# Metal, and OpenCL grade tests compare against.
add_executable(ToneZoneReferenceTest
    ${ALCEDO_TEST_ROOT}/edit/runtime/tone_zone_reference_test.cpp)
target_link_libraries(ToneZoneReferenceTest PRIVATE GTest::gtest_main)
gtest_discover_tests(ToneZoneReferenceTest TEST_PREFIX "ToneZoneReferenceTest."
    PROPERTIES LABELS "ci_core_flow;edit;runtime")
alcedo_register_test_target(ToneZoneReferenceTest edit)

# Develop lens resolution: LensCalibrationResolver against stored pre-G10.6 LensCalibOp parameters
# for CI RAW fixtures, catalog lens identity, DNG warp, and database failure.
add_executable(LensCalibDevelopResolveTest
  ${ALCEDO_TEST_ROOT}/edit/runtime/lens_calibration_resolver_test.cpp)
target_include_directories(LensCalibDevelopResolveTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(LensCalibDevelopResolveTest PRIVATE GTest::gtest_main EditRuntimeLens EditInput
  JSON ${ALCEDO_TEST_OPENCV_MIN_DEPS})
target_compile_definitions(LensCalibDevelopResolveTest PRIVATE
  ALCEDO_LENS_EXPECTED_PARAMETER_DIR="${ALCEDO_TEST_ROOT}/resources/expected_parameters/lens"
  ALCEDO_CI_RAW_FIXTURE_ROOT="${ALCEDO_TEST_ROOT}/resources/sample_images/ci_rawfiles")
gtest_discover_tests(LensCalibDevelopResolveTest TEST_PREFIX "LensCalibDevelopResolveTest."
  PROPERTIES LABELS "ci_core_flow;edit;operators")
alcedo_register_test_target(LensCalibDevelopResolveTest edit)

# Pipeline frame sink: CPU frame delivery to the sink interface.
add_executable(PipelineFrameSinkTest ${ALCEDO_TEST_ROOT}/edit/pipeline/pipeline_frame_sink_test.cpp)
target_include_directories(PipelineFrameSinkTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(PipelineFrameSinkTest PRIVATE GTest::gtest_main AcceleratorBackend
                                                    EditPipeline PipelineScheduler
                                                    ${ALCEDO_TEST_OPENCV_MIN_DEPS})
gtest_discover_tests(PipelineFrameSinkTest TEST_PREFIX "PipelineFrameSinkTest.")
alcedo_register_test_target(PipelineFrameSinkTest edit)

# Accelerator preference resolve rule, including the Vulkan preference (#1036).
add_executable(PipelineAcceleratorTest
    ${ALCEDO_TEST_ROOT}/edit/pipeline/pipeline_accelerator_test.cpp)
target_include_directories(PipelineAcceleratorTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(PipelineAcceleratorTest PRIVATE GTest::gtest_main AcceleratorBackend)
if(ALCEDO_VULKAN_ENABLED)
  target_link_libraries(PipelineAcceleratorTest PRIVATE VulkanContext)
endif()
gtest_discover_tests(PipelineAcceleratorTest TEST_PREFIX "PipelineAcceleratorTest.")
alcedo_register_test_target(PipelineAcceleratorTest edit)

# VulkanBackend, VulkanCommandContext, and the shared device and workspace templates on the local
# GPU with the validation layer (#1036, phase VK2).
if(ALCEDO_VULKAN_ENABLED)
  add_executable(GpuDagVulkanWorkspaceTest
    ${ALCEDO_TEST_ROOT}/edit/runtime/vulkan_workspace_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/vulkan_kernel_dispatch_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/vulkan_memory_lifetime_test.cpp)
  target_include_directories(GpuDagVulkanWorkspaceTest PUBLIC ${ALCEDO_INCLUDE_DIR})
  target_link_libraries(GpuDagVulkanWorkspaceTest PRIVATE GTest::gtest_main EditRuntimeVulkan)
  add_dependencies(GpuDagVulkanWorkspaceTest AlcedoVulkanKernels)
  gtest_discover_tests(GpuDagVulkanWorkspaceTest TEST_PREFIX "GpuDagVulkanWorkspaceTest."
    PROPERTIES LABELS "gpu;edit;runtime;vulkan")
  alcedo_register_test_target(GpuDagVulkanWorkspaceTest gpu)
endif()

# The Develop pass of Vulkan against the Develop pass of a reference backend on the same GPU
# (#1036, phase VK6, decision B9): OpenCL when the build has it (Windows), else Metal (macOS).
if(ALCEDO_VULKAN_ENABLED AND (ALCEDO_OPENCL_ENABLED OR ALCEDO_METAL_ENABLED))
  add_executable(VulkanDevelopTest ${ALCEDO_TEST_ROOT}/edit/runtime/vulkan_develop_test.cpp)
  target_include_directories(VulkanDevelopTest PUBLIC ${ALCEDO_INCLUDE_DIR})
  target_link_libraries(VulkanDevelopTest PRIVATE
    GTest::gtest_main EditRuntimeVulkanPasses RawProcessorOpVulkan EditInput EditGraph)
  if(ALCEDO_OPENCL_ENABLED)
    target_link_libraries(VulkanDevelopTest PRIVATE EditRuntimeOpenCl OpenClProgramLibrary)
  else()
    target_link_libraries(VulkanDevelopTest PRIVATE EditRuntimeMetal EditRuntimeLens RawProcessorOp)
    add_dependencies(VulkanDevelopTest GpuDagMetalShaders RawProcessorOpMetalShaders)
  endif()
  target_compile_definitions(VulkanDevelopTest PRIVATE
    ALCEDO_LENS_PROFILE_DB_DIR="${ALCEDO_SRC_DIR}/config/lens_calib"
    ALCEDO_CI_RAW_FIXTURE_ROOT="${ALCEDO_TEST_ROOT}/resources/sample_images/ci_rawfiles")
  add_dependencies(VulkanDevelopTest AlcedoVulkanKernels)
  gtest_discover_tests(VulkanDevelopTest TEST_PREFIX "VulkanDevelopTest."
    DISCOVERY_TIMEOUT 60
    PROPERTIES LABELS "gpu;edit;runtime;vulkan")
  alcedo_register_test_target(VulkanDevelopTest gpu)

  # The Neural Engine demosaic of the Vulkan Develop (#1036, phase VK16): the DemosaicNet modules and
  # the neural branch against the reference backend (CUDA on NVIDIA in a CUDA build, else OpenCL or
  # Metal), the model cache, and the failure rules.
  add_executable(VulkanNeuralDevelopTest
    ${ALCEDO_TEST_ROOT}/edit/runtime/vulkan_neural_develop_test.cpp)
  target_include_directories(VulkanNeuralDevelopTest PUBLIC ${ALCEDO_INCLUDE_DIR})
  target_link_libraries(VulkanNeuralDevelopTest PRIVATE
    GTest::gtest_main EditRuntimeVulkanPasses VulkanDemosaicNet EditInput EditGraph)
  if(ALCEDO_OPENCL_ENABLED)
    target_link_libraries(VulkanNeuralDevelopTest PRIVATE EditRuntimeOpenCl OpenClProgramLibrary)
  else()
    target_link_libraries(VulkanNeuralDevelopTest PRIVATE
      EditRuntimeMetal EditRuntimeLens RawProcessorOp)
    add_dependencies(VulkanNeuralDevelopTest GpuDagMetalShaders RawProcessorOpMetalShaders)
  endif()
  if(ALCEDO_CUDA_ENABLED)
    target_link_libraries(VulkanNeuralDevelopTest PRIVATE EditRuntimeCuda)
    target_compile_definitions(VulkanNeuralDevelopTest PRIVATE
      ALCEDO_VULKAN_NEURAL_CUDA_REFERENCE=1)
  endif()
  add_dependencies(VulkanNeuralDevelopTest AlcedoVulkanKernels)
  gtest_discover_tests(VulkanNeuralDevelopTest TEST_PREFIX "VulkanNeuralDevelopTest."
    DISCOVERY_TIMEOUT 60
    PROPERTIES LABELS "gpu;edit;runtime;vulkan")
  alcedo_register_test_target(VulkanNeuralDevelopTest gpu)

  # The time of the full-resolution neural Develop on Vulkan, CUDA, and OpenCL (Metal on macOS) on
  # the same GPU (#1036, phase VK16). A benchmark that runs by hand on an idle GPU in a Release
  # build; not a ctest test.
  add_executable(VulkanNeuralDevelopBenchmark
    ${ALCEDO_TEST_ROOT}/edit/runtime/vulkan_neural_develop_benchmark.cpp)
  target_include_directories(VulkanNeuralDevelopBenchmark PUBLIC ${ALCEDO_INCLUDE_DIR})
  target_link_libraries(VulkanNeuralDevelopBenchmark PRIVATE
    GTest::gtest_main EditRuntimeVulkanPasses VulkanNn EditInput EditGraph)
  if(ALCEDO_OPENCL_ENABLED)
    target_link_libraries(VulkanNeuralDevelopBenchmark PRIVATE EditRuntimeOpenCl OpenClProgramLibrary)
  else()
    target_link_libraries(VulkanNeuralDevelopBenchmark PRIVATE
      EditRuntimeMetal EditRuntimeLens RawProcessorOp)
    add_dependencies(VulkanNeuralDevelopBenchmark GpuDagMetalShaders RawProcessorOpMetalShaders)
  endif()
  if(ALCEDO_CUDA_ENABLED)
    target_link_libraries(VulkanNeuralDevelopBenchmark PRIVATE EditRuntimeCuda)
    target_compile_definitions(VulkanNeuralDevelopBenchmark PRIVATE
      ALCEDO_VULKAN_NEURAL_CUDA_REFERENCE=1)
  endif()
  add_dependencies(VulkanNeuralDevelopBenchmark AlcedoVulkanKernels)
  alcedo_register_test_target(VulkanNeuralDevelopBenchmark gpu)

  # GeometryResample, CameraToAp1, the raster input, and DisplayToAp1 of Vulkan against the host
  # evaluation, OpenColorIO, and the reference backend (#1036, phase VK7). Only test targets link
  # OpenColorIO.
  add_executable(VulkanGeometryColorTest
    ${ALCEDO_TEST_ROOT}/edit/runtime/vulkan_geometry_color_test.cpp)
  target_include_directories(VulkanGeometryColorTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
  target_link_libraries(VulkanGeometryColorTest PRIVATE
    GTest::gtest_main EditRuntimeVulkanPasses EditInput EditGraph EditRuntimeDrt Image
    opencv_imgproc Qt6::Gui OpenColorIO::OpenColorIO)
  if(ALCEDO_OPENCL_ENABLED)
    target_link_libraries(VulkanGeometryColorTest PRIVATE EditRuntimeOpenCl OpenClProgramLibrary)
  else()
    target_link_libraries(VulkanGeometryColorTest PRIVATE
      EditRuntimeMetal EditRuntimeLens RawProcessorOp)
    add_dependencies(VulkanGeometryColorTest GpuDagMetalShaders RawProcessorOpMetalShaders)
  endif()
  target_compile_definitions(VulkanGeometryColorTest PRIVATE
    ALCEDO_RASTER_FIXTURE_DIR="${ALCEDO_TEST_ROOT}/resources/raster")
  add_dependencies(VulkanGeometryColorTest AlcedoVulkanKernels)
  gtest_discover_tests(VulkanGeometryColorTest TEST_PREFIX "VulkanGeometryColorTest."
    DISCOVERY_TIMEOUT 60
    PROPERTIES LABELS "gpu;edit;runtime;vulkan;color")
  alcedo_register_test_target(VulkanGeometryColorTest gpu)

  # The point stages of the Color Grade on Vulkan against the reference backend, the host curve
  # input histogram, and the LUT cache (#1036, phase VK8).
  add_executable(VulkanPrimaryGradeTest
    ${ALCEDO_TEST_ROOT}/edit/runtime/vulkan_primary_grade_test.cpp)
  target_include_directories(VulkanPrimaryGradeTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
  target_link_libraries(VulkanPrimaryGradeTest PRIVATE
    GTest::gtest_main EditRuntimeVulkanPasses EditInput EditGraph)
  if(ALCEDO_OPENCL_ENABLED)
    target_link_libraries(VulkanPrimaryGradeTest PRIVATE EditRuntimeOpenCl OpenClProgramLibrary)
  else()
    target_link_libraries(VulkanPrimaryGradeTest PRIVATE
      EditRuntimeMetal EditRuntimeLens RawProcessorOp)
    add_dependencies(VulkanPrimaryGradeTest GpuDagMetalShaders RawProcessorOpMetalShaders)
  endif()
  add_dependencies(VulkanPrimaryGradeTest AlcedoVulkanKernels)
  gtest_discover_tests(VulkanPrimaryGradeTest TEST_PREFIX "VulkanPrimaryGradeTest."
    DISCOVERY_TIMEOUT 60
    PROPERTIES LABELS "gpu;edit;runtime;vulkan;grade")
  alcedo_register_test_target(VulkanPrimaryGradeTest gpu)

  # The neighborhood kernels (Sharpen, Clarity, Halation) on Vulkan against the OpenCL kernels and
  # a host evaluation (#1036, phase VK9).
  add_executable(VulkanNeighborhoodTest
    ${ALCEDO_TEST_ROOT}/edit/runtime/vulkan_neighborhood_test.cpp)
  target_include_directories(VulkanNeighborhoodTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
  target_link_libraries(VulkanNeighborhoodTest PRIVATE
    GTest::gtest_main EditRuntimeVulkanPasses EditInput EditGraph)
  if(ALCEDO_OPENCL_ENABLED)
    target_link_libraries(VulkanNeighborhoodTest PRIVATE EditRuntimeOpenCl OpenClProgramLibrary)
  else()
    target_link_libraries(VulkanNeighborhoodTest PRIVATE
      EditRuntimeMetal EditRuntimeLens RawProcessorOp)
    add_dependencies(VulkanNeighborhoodTest GpuDagMetalShaders RawProcessorOpMetalShaders)
  endif()
  add_dependencies(VulkanNeighborhoodTest AlcedoVulkanKernels)
  gtest_discover_tests(VulkanNeighborhoodTest TEST_PREFIX "VulkanNeighborhoodTest."
    DISCOVERY_TIMEOUT 60
    PROPERTIES LABELS "gpu;edit;runtime;vulkan;grade")
  alcedo_register_test_target(VulkanNeighborhoodTest gpu)

  # The Local Laplacian stage of the Color Grade (Shadows, Highlights) on Vulkan against the
  # reference backend (#1036, phase VK10).
  add_executable(VulkanLocalToneTest
    ${ALCEDO_TEST_ROOT}/edit/runtime/vulkan_local_tone_test.cpp)
  target_include_directories(VulkanLocalToneTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
  target_link_libraries(VulkanLocalToneTest PRIVATE
    GTest::gtest_main EditRuntimeVulkanPasses EditInput EditGraph)
  if(ALCEDO_OPENCL_ENABLED)
    target_link_libraries(VulkanLocalToneTest PRIVATE EditRuntimeOpenCl OpenClProgramLibrary)
  else()
    target_link_libraries(VulkanLocalToneTest PRIVATE
      EditRuntimeMetal EditRuntimeLens RawProcessorOp)
    add_dependencies(VulkanLocalToneTest GpuDagMetalShaders RawProcessorOpMetalShaders)
  endif()
  add_dependencies(VulkanLocalToneTest AlcedoVulkanKernels)
  gtest_discover_tests(VulkanLocalToneTest TEST_PREFIX "VulkanLocalToneTest."
    DISCOVERY_TIMEOUT 60
    PROPERTIES LABELS "gpu;edit;runtime;vulkan;grade")
  alcedo_register_test_target(VulkanLocalToneTest gpu)

  # MaskEvaluate, MaskUnion, the AI Mask Feather and Expand, and the coverage displays on Vulkan
  # against the reference backend and the shared independent references (#1036, phase VK11).
  add_executable(VulkanMaskTest
    ${ALCEDO_TEST_ROOT}/edit/runtime/vulkan_mask_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/vulkan_mask_harness_test.cpp)
  target_include_directories(VulkanMaskTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
  target_link_libraries(VulkanMaskTest PRIVATE
    GTest::gtest_main EditRuntimeVulkanPasses EditInput EditGraph)
  if(ALCEDO_OPENCL_ENABLED)
    target_link_libraries(VulkanMaskTest PRIVATE EditRuntimeOpenCl OpenClProgramLibrary)
  else()
    target_link_libraries(VulkanMaskTest PRIVATE EditRuntimeMetal EditRuntimeLens RawProcessorOp)
    add_dependencies(VulkanMaskTest GpuDagMetalShaders RawProcessorOpMetalShaders)
  endif()
  add_dependencies(VulkanMaskTest AlcedoVulkanKernels)
  gtest_discover_tests(VulkanMaskTest TEST_PREFIX "VulkanMaskTest."
    DISCOVERY_TIMEOUT 60
    PROPERTIES LABELS "gpu;edit;runtime;vulkan;mask")
  alcedo_register_test_target(VulkanMaskTest gpu)

  # The DiffusionFilter and the DRT on Vulkan against the reference backend, the CPU reference of
  # the scatter, and the OpenCL parameter bytes (#1036, phase VK12).
  add_executable(VulkanDrtTest
    ${ALCEDO_TEST_ROOT}/edit/runtime/vulkan_diffusion_filter_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/vulkan_drt_test.cpp)
  target_include_directories(VulkanDrtTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
  target_link_libraries(VulkanDrtTest PRIVATE
    GTest::gtest_main EditRuntimeVulkanPasses EditInput EditGraph EditRuntimeDrt)
  if(ALCEDO_OPENCL_ENABLED)
    target_link_libraries(VulkanDrtTest PRIVATE EditRuntimeOpenCl OpenClProgramLibrary)
  else()
    target_link_libraries(VulkanDrtTest PRIVATE EditRuntimeMetal EditRuntimeLens RawProcessorOp)
    add_dependencies(VulkanDrtTest GpuDagMetalShaders RawProcessorOpMetalShaders)
  endif()
  add_dependencies(VulkanDrtTest AlcedoVulkanKernels)
  gtest_discover_tests(VulkanDrtTest TEST_PREFIX "VulkanDrtTest."
    DISCOVERY_TIMEOUT 60
    PROPERTIES LABELS "gpu;edit;runtime;vulkan;drt")
  alcedo_register_test_target(VulkanDrtTest gpu)

  # The film print on Vulkan against the reference backend: CUDA on an NVIDIA GPU of a build with
  # CUDA, else OpenCL or Metal (#1036, phase VK13).
  add_executable(VulkanFilmPrintTest ${ALCEDO_TEST_ROOT}/edit/runtime/vulkan_film_print_test.cpp)
  target_include_directories(VulkanFilmPrintTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
  target_link_libraries(VulkanFilmPrintTest PRIVATE
    GTest::gtest_main EditRuntimeVulkanPasses EditInput EditGraph EditRuntimeDrt EditRuntimeFilm)
  if(ALCEDO_OPENCL_ENABLED)
    target_link_libraries(VulkanFilmPrintTest PRIVATE EditRuntimeOpenCl OpenClProgramLibrary)
  else()
    target_link_libraries(VulkanFilmPrintTest PRIVATE EditRuntimeMetal EditRuntimeLens RawProcessorOp)
    add_dependencies(VulkanFilmPrintTest GpuDagMetalShaders RawProcessorOpMetalShaders)
  endif()
  if(ALCEDO_CUDA_ENABLED)
    target_link_libraries(VulkanFilmPrintTest PRIVATE EditRuntimeCuda)
    target_compile_definitions(VulkanFilmPrintTest PRIVATE ALCEDO_VULKAN_FILM_PRINT_CUDA_REFERENCE=1)
  endif()
  add_dependencies(VulkanFilmPrintTest AlcedoVulkanKernels)
  # The film print reads the resources from config/film_print next to the executable, as the
  # product does. They are not in Git, so with no resource directory the cases skip.
  if(ALCEDO_FILM_PRINT_RESOURCE_DIR)
    add_custom_command(TARGET VulkanFilmPrintTest POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
        "${ALCEDO_FILM_PRINT_RESOURCE_DIR}"
        "$<TARGET_FILE_DIR:VulkanFilmPrintTest>/config/film_print"
      VERBATIM)
  endif()
  gtest_discover_tests(VulkanFilmPrintTest TEST_PREFIX "VulkanFilmPrintTest."
    DISCOVERY_TIMEOUT 60
    PROPERTIES LABELS "gpu;edit;runtime;vulkan;film")
  alcedo_register_test_target(VulkanFilmPrintTest gpu)

  # The film grain on Vulkan (#1036, phase VK14): the DRT/Post Film Grain and the grain of the
  # negative against the reference backend of the film print test, and the statistical checks of
  # the OpenCL and CUDA grain tests.
  add_executable(VulkanFilmGrainTest ${ALCEDO_TEST_ROOT}/edit/runtime/vulkan_film_grain_test.cpp)
  target_include_directories(VulkanFilmGrainTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
  target_link_libraries(VulkanFilmGrainTest PRIVATE
    GTest::gtest_main EditRuntimeVulkanPasses EditInput EditGraph EditRuntimeDrt EditRuntimeFilm)
  if(ALCEDO_OPENCL_ENABLED)
    target_link_libraries(VulkanFilmGrainTest PRIVATE EditRuntimeOpenCl OpenClProgramLibrary)
  else()
    target_link_libraries(VulkanFilmGrainTest PRIVATE EditRuntimeMetal EditRuntimeLens RawProcessorOp)
    add_dependencies(VulkanFilmGrainTest GpuDagMetalShaders RawProcessorOpMetalShaders)
  endif()
  if(ALCEDO_CUDA_ENABLED)
    target_link_libraries(VulkanFilmGrainTest PRIVATE EditRuntimeCuda)
    target_compile_definitions(VulkanFilmGrainTest PRIVATE ALCEDO_VULKAN_FILM_PRINT_CUDA_REFERENCE=1)
  endif()
  if(ALCEDO_FILM_PRINT_EXPECTED_DIR)
    target_compile_definitions(VulkanFilmGrainTest PRIVATE
      ALCEDO_FILM_PRINT_EXPECTED_DIR="${ALCEDO_FILM_PRINT_EXPECTED_DIR}")
  endif()
  add_dependencies(VulkanFilmGrainTest AlcedoVulkanKernels)
  if(ALCEDO_FILM_PRINT_RESOURCE_DIR)
    add_custom_command(TARGET VulkanFilmGrainTest POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
        "${ALCEDO_FILM_PRINT_RESOURCE_DIR}"
        "$<TARGET_FILE_DIR:VulkanFilmGrainTest>/config/film_print"
      VERBATIM)
  endif()
  gtest_discover_tests(VulkanFilmGrainTest TEST_PREFIX "VulkanFilmGrainTest."
    DISCOVERY_TIMEOUT 60
    PROPERTIES LABELS "gpu;edit;runtime;vulkan;film")
  alcedo_register_test_target(VulkanFilmGrainTest gpu)

  # The export of the Vulkan backend through PipelineExecutor: the export split of plan section 4.2
  # (#1036, phase VK17), the memory of an export queue, and the AI Denoise session of an export
  # queue (#1287, a test platform).
  add_executable(VulkanExportTest ${ALCEDO_TEST_ROOT}/edit/runtime/vulkan_export_test.cpp)
  target_include_directories(VulkanExportTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
  target_compile_definitions(VulkanExportTest PRIVATE
    ALCEDO_AI_DENOISE_TEST_TEMP_ROOT="${CMAKE_SOURCE_DIR}/build/tmp/vulkan-export-ai-denoise-test")
  target_link_libraries(VulkanExportTest PRIVATE
    GTest::gtest_main EditPipeline AcceleratorBackend EditRuntimeVulkanPasses EditInput EditGraph
    Image)
  add_dependencies(VulkanExportTest AlcedoVulkanKernels)
  if(ALCEDO_FILM_PRINT_RESOURCE_DIR)
    add_custom_command(TARGET VulkanExportTest POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
        "${ALCEDO_FILM_PRINT_RESOURCE_DIR}"
        "$<TARGET_FILE_DIR:VulkanExportTest>/config/film_print"
      VERBATIM)
  endif()
  gtest_discover_tests(VulkanExportTest TEST_PREFIX "VulkanExportTest."
    DISCOVERY_TIMEOUT 60
    PROPERTIES LABELS "gpu;edit;runtime;vulkan")
  alcedo_register_test_target(VulkanExportTest gpu)

  # The Vulkan fatal conditions of a render and their error records (#1301): a kernel folder
  # without one module, the test switch of each other condition, and the second try of a render
  # that is out of device memory.
  add_executable(VulkanBackendErrorTest
    ${ALCEDO_TEST_ROOT}/edit/runtime/vulkan_backend_error_test.cpp)
  target_include_directories(VulkanBackendErrorTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
  target_link_libraries(VulkanBackendErrorTest PRIVATE
    GTest::gtest_main EditPipeline EditRuntimeVulkanPasses EditInput EditGraph Image)
  add_dependencies(VulkanBackendErrorTest AlcedoVulkanKernels)
  gtest_discover_tests(VulkanBackendErrorTest TEST_PREFIX "VulkanBackendErrorTest."
    DISCOVERY_TIMEOUT 60
    PROPERTIES LABELS "gpu;edit;runtime;vulkan")
  alcedo_register_test_target(VulkanBackendErrorTest gpu)

  # The stage times of a full-resolution export on Vulkan, CUDA, or OpenCL (#1283). A
  # measurement tool for the Release build with its own arguments; not a ctest test.
  add_executable(ExportStageBenchmark ${ALCEDO_TEST_ROOT}/edit/runtime/export_stage_benchmark.cpp)
  target_include_directories(ExportStageBenchmark PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
  target_link_libraries(ExportStageBenchmark PRIVATE
    EditPipeline AcceleratorBackend EditRuntimeVulkanPasses EditInput EditGraph Image ImageWriter
    ExportRecipe)
  add_dependencies(ExportStageBenchmark AlcedoVulkanKernels)
  if(ALCEDO_FILM_PRINT_RESOURCE_DIR)
    add_custom_command(TARGET ExportStageBenchmark POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
        "${ALCEDO_FILM_PRINT_RESOURCE_DIR}"
        "$<TARGET_FILE_DIR:ExportStageBenchmark>/config/film_print"
      VERBATIM)
  endif()
  alcedo_register_test_target(ExportStageBenchmark gpu)

  # The DRT dispatch times of ALDRT, OpenDRT, and ACES 2.0 on Vulkan (ALDRT plan, phase AL1). A
  # measurement tool for the Release build with its own arguments; not a ctest test.
  add_executable(DrtDisplayBenchmark ${ALCEDO_TEST_ROOT}/edit/runtime/drt_display_benchmark.cpp)
  target_include_directories(DrtDisplayBenchmark PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
  target_link_libraries(DrtDisplayBenchmark PRIVATE
    EditRuntimeVulkanPasses EditInput EditGraph EditRuntimeDrt)
  add_dependencies(DrtDisplayBenchmark AlcedoVulkanKernels)
  alcedo_register_test_target(DrtDisplayBenchmark gpu)

  # The color probe of the Vulkan scope analyzer (#1388): the probe kernel and the host copy of a
  # staged frame. No OpenCL, so it runs on macOS with MoltenVK too.
  add_executable(VulkanScopeProbeTest ${ALCEDO_TEST_ROOT}/edit/runtime/vulkan_scope_probe_test.cpp)
  target_include_directories(VulkanScopeProbeTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
  target_link_libraries(VulkanScopeProbeTest PRIVATE GTest::gtest_main EditScope EditRuntimeVulkan)
  add_dependencies(VulkanScopeProbeTest AlcedoVulkanKernels)
  gtest_discover_tests(VulkanScopeProbeTest TEST_PREFIX "VulkanScopeProbeTest."
    DISCOVERY_TIMEOUT 60
    PROPERTIES LABELS "gpu;edit;scope;vulkan")
  alcedo_register_test_target(VulkanScopeProbeTest gpu)

  # The read times of the color probe on Vulkan (#1388): the probe kernel round trip of one
  # pointer move, the host copy of a staged frame, and a read from the copy. A measurement tool
  # with its own output; not a ctest test.
  add_executable(ColorProbeBenchmark ${ALCEDO_TEST_ROOT}/edit/runtime/color_probe_benchmark.cpp)
  target_include_directories(ColorProbeBenchmark PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
  target_link_libraries(ColorProbeBenchmark PRIVATE EditScope EditRuntimeVulkan)
  add_dependencies(ColorProbeBenchmark AlcedoVulkanKernels)
  alcedo_register_test_target(ColorProbeBenchmark gpu)

  # The Vulkan scope analyzer against the OpenCL scope analyzer on the same GPU (#1036, phase VK17).
  if(ALCEDO_OPENCL_ENABLED)
    add_executable(VulkanScopeAnalyzerTest
      ${ALCEDO_TEST_ROOT}/edit/runtime/vulkan_scope_analyzer_test.cpp)
    target_include_directories(VulkanScopeAnalyzerTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
    target_link_libraries(VulkanScopeAnalyzerTest PRIVATE
      GTest::gtest_main EditScope EditRuntimeVulkan OpenClContext OpenClProgramLibrary)
    add_dependencies(VulkanScopeAnalyzerTest AlcedoVulkanKernels)
    gtest_discover_tests(VulkanScopeAnalyzerTest TEST_PREFIX "VulkanScopeAnalyzerTest."
      DISCOVERY_TIMEOUT 60
      PROPERTIES LABELS "gpu;edit;scope;vulkan")
    alcedo_register_test_target(VulkanScopeAnalyzerTest gpu)
  endif()
endif()

# Vulkan against OpenCL on the same GPU (#1036, phase VK3, decision B9): the shared color math
# and the crop and resize of the Develop pass. The OpenCL side runs the product sources.
if(ALCEDO_VULKAN_ENABLED AND ALCEDO_OPENCL_ENABLED)
  add_executable(VulkanColorMathTest ${ALCEDO_TEST_ROOT}/edit/runtime/vulkan_color_math_test.cpp)
  target_include_directories(VulkanColorMathTest PUBLIC ${ALCEDO_INCLUDE_DIR})
  target_link_libraries(VulkanColorMathTest PRIVATE
    GTest::gtest_main EditRuntimeVulkan OpenClProgramLibrary)
  target_compile_definitions(VulkanColorMathTest PRIVATE
    ALCEDO_COLOR_ENCODING_MATH_H_PATH="${ALCEDO_INCLUDE_DIR}/color/color_encoding_math.h"
    ALCEDO_OPENCL_OKLAB_CL_PATH="${ALCEDO_SRC_DIR}/edit/runtime/opencl/shader/oklab.cl")
  add_dependencies(VulkanColorMathTest AlcedoVulkanKernels)
  gtest_discover_tests(VulkanColorMathTest TEST_PREFIX "VulkanColorMathTest."
    PROPERTIES LABELS "gpu;edit;runtime;vulkan;opencl")
  alcedo_register_test_target(VulkanColorMathTest gpu)

  add_executable(VulkanGeometryTest ${ALCEDO_TEST_ROOT}/edit/runtime/vulkan_geometry_test.cpp)
  target_include_directories(VulkanGeometryTest PUBLIC ${ALCEDO_INCLUDE_DIR})
  target_link_libraries(VulkanGeometryTest PRIVATE
    GTest::gtest_main EditRuntimeVulkan OpenClGeometryUtils OpenClProgramLibrary)
  add_dependencies(VulkanGeometryTest AlcedoVulkanKernels)
  gtest_discover_tests(VulkanGeometryTest TEST_PREFIX "VulkanGeometryTest."
    PROPERTIES LABELS "gpu;edit;runtime;vulkan;opencl")
  alcedo_register_test_target(VulkanGeometryTest gpu)

  # Phase VK5: the lens calibration (also against the CPU reference of the OpenCL lens test) and
  # the DNG WarpRectilinear of the Develop pass.
  add_executable(VulkanLensCalibTest ${ALCEDO_TEST_ROOT}/edit/runtime/vulkan_lens_calib_test.cpp)
  target_include_directories(VulkanLensCalibTest PUBLIC ${ALCEDO_INCLUDE_DIR})
  target_link_libraries(VulkanLensCalibTest PRIVATE
    GTest::gtest_main EditRuntimeLensVulkan EditRuntimeLens OpenClGeometryUtils
    OpenClProgramLibrary ImageBuffer)
  add_dependencies(VulkanLensCalibTest AlcedoVulkanKernels)
  gtest_discover_tests(VulkanLensCalibTest TEST_PREFIX "VulkanLensCalibTest."
    PROPERTIES LABELS "gpu;edit;runtime;vulkan;opencl")
  alcedo_register_test_target(VulkanLensCalibTest gpu)

  add_executable(VulkanDngWarpTest ${ALCEDO_TEST_ROOT}/edit/runtime/vulkan_dng_warp_test.cpp)
  target_include_directories(VulkanDngWarpTest PUBLIC ${ALCEDO_INCLUDE_DIR})
  target_link_libraries(VulkanDngWarpTest PRIVATE
    GTest::gtest_main EditRuntimeVulkan EditRuntimeOpenCl EditInput OpenClProgramLibrary)
  target_compile_definitions(VulkanDngWarpTest PRIVATE
    ALCEDO_CI_RAW_FIXTURE_ROOT="${ALCEDO_TEST_ROOT}/resources/sample_images/ci_rawfiles")
  add_dependencies(VulkanDngWarpTest AlcedoVulkanKernels)
  gtest_discover_tests(VulkanDngWarpTest TEST_PREFIX "VulkanDngWarpTest."
    DISCOVERY_TIMEOUT 60
    PROPERTIES LABELS "gpu;edit;runtime;vulkan;opencl")
  alcedo_register_test_target(VulkanDngWarpTest gpu)
endif()

add_executable(PipelineSchedulerRequestIdTest
    ${ALCEDO_TEST_ROOT}/renderer/pipeline_scheduler_request_id_test.cpp)
target_include_directories(PipelineSchedulerRequestIdTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
target_link_libraries(PipelineSchedulerRequestIdTest PRIVATE GTest::gtest_main EditPipeline
                                                    PipelineScheduler EditorRhiViewport EditGraph
                                                    ${ALCEDO_TEST_OPENCV_MIN_DEPS})
gtest_discover_tests(PipelineSchedulerRequestIdTest TEST_PREFIX "PipelineSchedulerRequestIdTest.")
alcedo_register_test_target(PipelineSchedulerRequestIdTest edit)

# Commit graph: topology, LCA, serialization.
add_executable(CommitGraphTest ${ALCEDO_TEST_ROOT}/edit/history/commit_graph_test.cpp)
target_include_directories(CommitGraphTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(CommitGraphTest ProjectService PipelineHistory Storage GTest::gtest_main)
gtest_discover_tests(CommitGraphTest TEST_PREFIX "CommitGraphTest."
  PROPERTIES LABELS "ci_core_flow;edit;history;commit_graph")
alcedo_register_test_target(CommitGraphTest edit)

# Document root/checkpoint serialized pipeline state, format table, and open-boundary rejection.
add_executable(PipelineDocumentCheckpointTest
  ${ALCEDO_TEST_ROOT}/edit/history/pipeline_document_checkpoint_test.cpp)
target_include_directories(PipelineDocumentCheckpointTest
  PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_ROOT}/edit/graph)
target_link_libraries(PipelineDocumentCheckpointTest
  PipelineHistoryApplier PipelineHistory EditGraph ProjectService GTest::gtest_main)
target_compile_definitions(PipelineDocumentCheckpointTest PRIVATE
  PIPELINE_HISTORY_FORMAT_EXPECTED_SERIALIZED_DIR="${ALCEDO_TEST_ROOT}/edit/history/expected_serialized"
  ALCEDO_EXPECTED_JSON_DIR="${ALCEDO_TEST_ROOT}/resources/expected_json")
gtest_discover_tests(PipelineDocumentCheckpointTest
  TEST_PREFIX "PipelineDocumentCheckpointTest."
  PROPERTIES LABELS "ci_core_flow;edit;history")
alcedo_register_test_target(PipelineDocumentCheckpointTest edit)

# Default Color Grade naming, serialized counter, typed replay, and exact restoration.
add_executable(PipelineDocumentDefaultNameTest
  ${ALCEDO_TEST_ROOT}/edit/history/pipeline_document_default_name_test.cpp)
target_include_directories(PipelineDocumentDefaultNameTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(PipelineDocumentDefaultNameTest
  PipelineHistoryApplier PipelineHistory EditGraph GTest::gtest_main)
gtest_discover_tests(PipelineDocumentDefaultNameTest
  TEST_PREFIX "PipelineDocumentDefaultNameTest."
  PROPERTIES LABELS "ci_core_flow;edit;history")
alcedo_register_test_target(PipelineDocumentDefaultNameTest edit)

# Typed pipeline-edit batch schema, canonical JSON, and commit identity.
add_executable(PipelineEditBatchTest ${ALCEDO_TEST_ROOT}/edit/history/pipeline_edit_batch_test.cpp)
target_include_directories(PipelineEditBatchTest PUBLIC ${ALCEDO_INCLUDE_DIR}
  ${ALCEDO_TEST_ROOT}/edit/graph)
target_link_libraries(PipelineEditBatchTest PipelineHistory GTest::gtest_main)
target_compile_definitions(PipelineEditBatchTest PRIVATE
  PIPELINE_EDIT_BATCH_EXPECTED_SERIALIZED_DIR="${ALCEDO_TEST_ROOT}/edit/history/expected_serialized")
gtest_discover_tests(PipelineEditBatchTest TEST_PREFIX "PipelineEditBatchTest."
  PROPERTIES LABELS "ci_core_flow;edit;history")
alcedo_register_test_target(PipelineEditBatchTest edit)

# GPU DAG Phase G1: Model, DTO, PipelineGraph, format v2 JSON; DRT runtime resolution and ACES math.
add_executable(GpuDagModelGraphTest
  ${ALCEDO_TEST_ROOT}/edit/graph/default_pipeline_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/graph/adjustment_ownership_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/graph/graph_validation_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/graph/pipeline_graph_command_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/graph/parameter_revision_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/graph/pipeline_document_freeze_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/graph/pipeline_graph_snapshot_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/graph/json_roundtrip_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/graph/drt_diffusion_filter_model_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/graph/drt_film_format_model_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/graph/drt_film_print_model_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/graph/drt_aldrt_model_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/graph/drt_stored_open_drt_model_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/graph/lmt_model_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/graph/color_wheel_tone_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/graph/tone_curve_spline_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/graph/curve_model_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/graph/color_grade_mask_model_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/graph/header_hygiene_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/graph/develop_color_transform_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/graph/develop_raster_input_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/graph/develop_ai_denoise_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/runtime/drt_output_resolver_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/runtime/aldrt_runtime_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/runtime/aces_odt_numeric_stability_test.cpp)
target_include_directories(GpuDagModelGraphTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(GpuDagModelGraphTest PRIVATE GTest::gtest_main EditGraph EditRuntime)
target_compile_definitions(GpuDagModelGraphTest PRIVATE
  ALCEDO_MODEL_HEADER_ROOT="${ALCEDO_INCLUDE_DIR}/edit/operators/models"
  ALCEDO_GRAPH_HEADER_ROOT="${ALCEDO_INCLUDE_DIR}/edit/graph"
  ALCEDO_MASK_HEADER_ROOT="${ALCEDO_INCLUDE_DIR}/edit/mask"
  ALCEDO_EXPECTED_JSON_ROOT="${ALCEDO_TEST_ROOT}/resources/expected_json")
gtest_discover_tests(GpuDagModelGraphTest TEST_PREFIX "GpuDagModelGraphTest."
  PROPERTIES LABELS "ci_core_flow;edit;graph")
alcedo_register_test_target(GpuDagModelGraphTest edit)

# Film print DRT: resources and host tables, with no GPU. The comparison with the lab values needs
# the output of build_product_resources.py of alcedo-film-lab, which is not in Git.
add_executable(FilmPrintTablesTest
  ${ALCEDO_TEST_ROOT}/edit/runtime/film_print_tables_test.cpp)
target_include_directories(FilmPrintTablesTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(FilmPrintTablesTest PRIVATE GTest::gtest_main EditRuntimeFilm Sha256Digest)
if(ALCEDO_FILM_PRINT_RESOURCE_DIR AND ALCEDO_FILM_PRINT_EXPECTED_DIR)
  target_compile_definitions(FilmPrintTablesTest PRIVATE
    ALCEDO_FILM_PRINT_RESOURCE_DIR="${ALCEDO_FILM_PRINT_RESOURCE_DIR}"
    ALCEDO_FILM_PRINT_EXPECTED_DIR="${ALCEDO_FILM_PRINT_EXPECTED_DIR}")
endif()
gtest_discover_tests(FilmPrintTablesTest TEST_PREFIX "FilmPrintTablesTest."
  PROPERTIES LABELS "edit;runtime;film_print")
alcedo_register_test_target(FilmPrintTablesTest edit)

# Tone Curve presets (#891): point rules, 18% grey, and the neutral axis against the study.
add_executable(ToneCurvePresetTest
  ${ALCEDO_TEST_ROOT}/edit/runtime/tone_curve_preset_test.cpp)
target_include_directories(ToneCurvePresetTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(ToneCurvePresetTest PRIVATE GTest::gtest_main EditGraph ProfileToneCurve Image)
gtest_discover_tests(ToneCurvePresetTest TEST_PREFIX "ToneCurvePresetTest."
  PROPERTIES LABELS "edit;runtime")
alcedo_register_test_target(ToneCurvePresetTest edit ci_core)

# Tone Curve presets (#891): the film sources of the study, from the film print point stages. The
# check needs the film print resources, which are not in Git.
add_executable(ToneCurvePresetFilmSourceTest
  ${ALCEDO_TEST_ROOT}/edit/runtime/tone_curve_preset_film_source_test.cpp)
target_include_directories(ToneCurvePresetFilmSourceTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(ToneCurvePresetFilmSourceTest PRIVATE GTest::gtest_main EditRuntimeFilm)
if(ALCEDO_FILM_PRINT_RESOURCE_DIR)
  target_compile_definitions(ToneCurvePresetFilmSourceTest PRIVATE
    ALCEDO_FILM_PRINT_RESOURCE_DIR="${ALCEDO_FILM_PRINT_RESOURCE_DIR}")
endif()
gtest_discover_tests(ToneCurvePresetFilmSourceTest TEST_PREFIX "ToneCurvePresetFilmSourceTest."
  PROPERTIES LABELS "edit;runtime;film_print")
alcedo_register_test_target(ToneCurvePresetFilmSourceTest edit)

# Executor ownership refactor P0: cost of the whole-document copy, static plan key, and Grade
# parameter packing, recorded before P2 replaces the copy with a copy-on-write freeze.
add_executable(PipelineDocumentCopyCostTest
  ${ALCEDO_TEST_ROOT}/edit/graph/pipeline_document_copy_cost_test.cpp)
target_include_directories(PipelineDocumentCopyCostTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(PipelineDocumentCopyCostTest PRIVATE GTest::gtest_main EditGraph EditRuntime)
if(ALCEDO_ENABLE_BRUSH_MASK)
  target_link_libraries(PipelineDocumentCopyCostTest PRIVATE EditMaskBrush)
endif()
gtest_discover_tests(PipelineDocumentCopyCostTest TEST_PREFIX "PipelineDocumentCopyCostTest."
  PROPERTIES LABELS "edit;graph;benchmark")
alcedo_register_test_target(PipelineDocumentCopyCostTest edit)

# GPU DAG Phase G3: RenderGeometryResolver (CPU).
add_executable(GpuDagGeometryTest
  ${ALCEDO_TEST_ROOT}/edit/geometry/crop_frame_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/geometry/render_geometry_resolver_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/geometry/sampling_and_document_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/geometry/document_geometry_use_test.cpp)
target_include_directories(GpuDagGeometryTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(GpuDagGeometryTest PRIVATE GTest::gtest_main EditGeometry EditGraph EditRuntime)
target_compile_definitions(GpuDagGeometryTest PRIVATE
  ALCEDO_MODEL_HEADER_ROOT="${ALCEDO_INCLUDE_DIR}/edit/operators/models"
  ALCEDO_GEOMETRY_HEADER_ROOT="${ALCEDO_INCLUDE_DIR}/edit/geometry")
gtest_discover_tests(GpuDagGeometryTest TEST_PREFIX "GpuDagGeometryTest."
  PROPERTIES LABELS "ci_core_flow;edit;geometry")
alcedo_register_test_target(GpuDagGeometryTest edit)

if(ALCEDO_ENABLE_BRUSH_MASK)
  # Current Brush format identities, raster-only rejection, and later test names.
  add_executable(BrushSourceFormatBoundaryTest
    ${ALCEDO_TEST_ROOT}/edit/mask/brush_source_format_boundary_test.cpp)
  target_include_directories(BrushSourceFormatBoundaryTest
    PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_ROOT}/edit/graph)
  target_link_libraries(BrushSourceFormatBoundaryTest
    PRIVATE GTest::gtest_main EditMaskBrush EditGraph)
  gtest_discover_tests(BrushSourceFormatBoundaryTest
    TEST_PREFIX "BrushSourceFormatBoundaryTest."
    PROPERTIES LABELS "ci_core_flow;edit;mask")
  alcedo_register_test_target(BrushSourceFormatBoundaryTest edit)

  # Parameterized Brush source, owner operations, and JSON.
  add_executable(BrushParameterizedSourceTest
    ${ALCEDO_TEST_ROOT}/edit/mask/brush_parameterized_source_test.cpp)
  target_include_directories(BrushParameterizedSourceTest
    PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_ROOT}/edit/graph)
  target_link_libraries(BrushParameterizedSourceTest
    PRIVATE GTest::gtest_main EditGraph EditMaskBrush)
  gtest_discover_tests(BrushParameterizedSourceTest
    TEST_PREFIX "BrushParameterizedSourceTest."
    PROPERTIES LABELS "ci_core_flow;edit;mask")
  alcedo_register_test_target(BrushParameterizedSourceTest edit)

  # Canonical Brush sampling and spatial index.
  add_executable(BrushCanonicalSamplerTest
    ${ALCEDO_TEST_ROOT}/edit/mask/brush_canonical_sampler_test.cpp)
  target_include_directories(BrushCanonicalSamplerTest PUBLIC ${ALCEDO_INCLUDE_DIR})
  target_link_libraries(BrushCanonicalSamplerTest PRIVATE GTest::gtest_main EditMaskBrush)
  gtest_discover_tests(BrushCanonicalSamplerTest
    TEST_PREFIX "BrushCanonicalSamplerTest."
    PROPERTIES LABELS "ci_core_flow;edit;mask")
  alcedo_register_test_target(BrushCanonicalSamplerTest edit)

  add_executable(BrushSpatialIndexTest
    ${ALCEDO_TEST_ROOT}/edit/mask/brush_spatial_index_test.cpp)
  target_include_directories(BrushSpatialIndexTest PUBLIC ${ALCEDO_INCLUDE_DIR})
  target_link_libraries(BrushSpatialIndexTest PRIVATE GTest::gtest_main EditMaskBrush)
  gtest_discover_tests(BrushSpatialIndexTest
    TEST_PREFIX "BrushSpatialIndexTest."
    PROPERTIES LABELS "ci_core_flow;edit;mask")
  alcedo_register_test_target(BrushSpatialIndexTest edit)
endif()

add_executable(AnalyticMaskEditTest
  ${ALCEDO_TEST_ROOT}/edit/mask/analytic_mask_edit_test.cpp)
target_include_directories(AnalyticMaskEditTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(AnalyticMaskEditTest PRIVATE GTest::gtest_main EditMaskCore)
gtest_discover_tests(AnalyticMaskEditTest
  TEST_PREFIX "AnalyticMaskEditTest."
  PROPERTIES LABELS "ci_core_flow;edit;mask")
alcedo_register_test_target(AnalyticMaskEditTest edit)

# SM6.1: AI Mask coverage texture (Feather and Expand) and the default Mask asset reader.
add_executable(AiMaskCoverageTextureTest
  ${ALCEDO_TEST_ROOT}/edit/mask/ai_mask_coverage_texture_test.cpp)
target_include_directories(AiMaskCoverageTextureTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(AiMaskCoverageTextureTest PRIVATE GTest::gtest_main EditMaskRaster)
gtest_discover_tests(AiMaskCoverageTextureTest
  TEST_PREFIX "AiMaskCoverageTextureTest."
  PROPERTIES LABELS "ci_core_flow;edit;mask;ai_mask")
alcedo_register_test_target(AiMaskCoverageTextureTest edit)

# SM8.1: AI Mask coverage owner of the render workspace (source and edge-result stages, candidate
# replacement, read lifetime, errors) over a host resource factory.
add_executable(MaskCoverageTextureCacheTest
  ${ALCEDO_TEST_ROOT}/edit/runtime/mask_coverage_texture_cache_test.cpp)
target_include_directories(MaskCoverageTextureCacheTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(MaskCoverageTextureCacheTest PRIVATE GTest::gtest_main EditMaskRaster)
gtest_discover_tests(MaskCoverageTextureCacheTest
  TEST_PREFIX "MaskCoverageTextureCacheTest."
  PROPERTIES LABELS "ci_core_flow;edit;runtime;ai_mask")
alcedo_register_test_target(MaskCoverageTextureCacheTest edit)

# Host GraphImageCache retention: LRU budget vs live writes, injected allocation failure.
add_executable(GraphImageCacheRetentionTest
  ${ALCEDO_TEST_ROOT}/edit/runtime/graph_image_cache_retention_test.cpp)
target_include_directories(GraphImageCacheRetentionTest PUBLIC ${ALCEDO_INCLUDE_DIR})
target_link_libraries(GraphImageCacheRetentionTest PRIVATE GTest::gtest_main EditRuntime)
gtest_discover_tests(GraphImageCacheRetentionTest TEST_PREFIX "GraphImageCacheRetentionTest."
  PROPERTIES LABELS "ci_core_flow;edit;runtime")
alcedo_register_test_target(GraphImageCacheRetentionTest edit ci_core)

# GPU DAG Phase G3: CUDA GeometryResamplePass.
if(ALCEDO_CUDA_ENABLED)
  qt_add_executable(PipelineDocumentRenderTest
    ${ALCEDO_TEST_ROOT}/edit/pipeline/pipeline_document_render_test.cpp)
  target_include_directories(PipelineDocumentRenderTest PRIVATE ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
  target_link_libraries(PipelineDocumentRenderTest PRIVATE
    GTest::gtest_main EditPipeline EditRuntimeCuda Image ThreadPool)
  gtest_discover_tests(PipelineDocumentRenderTest TEST_PREFIX "PipelineDocumentRenderTest."
    PROPERTIES LABELS "gpu;edit;pipeline;product")
  alcedo_register_test_target(PipelineDocumentRenderTest gpu)
endif()

# GPU DAG Phase G4: CPU RawInputLoader / GraphCompiler (no CUDA required).
add_executable(DngColorProfileTest ${ALCEDO_TEST_ROOT}/edit/runtime/dng_color_profile_test.cpp)
target_include_directories(DngColorProfileTest PRIVATE ${ALCEDO_INCLUDE_DIR})
target_link_libraries(DngColorProfileTest PRIVATE GTest::gtest_main EditRuntime Image)
gtest_discover_tests(DngColorProfileTest TEST_PREFIX "DngColorProfileTest.")
alcedo_register_test_target(DngColorProfileTest edit)

# DCP camera profile reference in the Develop payload and the effective profile on the scalar
# render path (color transform, table packing, content keys). No GPU.
add_executable(DcpCameraProfileRenderTest
  ${ALCEDO_TEST_ROOT}/edit/runtime/dcp_camera_profile_render_test.cpp)
target_include_directories(DcpCameraProfileRenderTest PRIVATE ${ALCEDO_INCLUDE_DIR}
  ${ALCEDO_TEST_ROOT}/edit)
target_link_libraries(DcpCameraProfileRenderTest PRIVATE GTest::gtest_main EditInput EditRuntime
  Image)
target_compile_definitions(DcpCameraProfileRenderTest PRIVATE
  ALCEDO_EXPECTED_JSON_DIR="${ALCEDO_TEST_ROOT}/resources/expected_json")
gtest_discover_tests(DcpCameraProfileRenderTest TEST_PREFIX "DcpCameraProfileRenderTest."
  PROPERTIES LABELS "ci_core_flow;edit;runtime")
alcedo_register_test_target(DcpCameraProfileRenderTest edit ci_core)

add_executable(GpuDagRawInputTest
  ${ALCEDO_TEST_ROOT}/edit/input/raw_input_loader_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/input/raster_input_loader_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/input/prepared_source_cache_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/runtime/develop_ai_denoise_input_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/runtime/adjustment_runtime_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/runtime/grade_schedule_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/runtime/scene_work_image_pair_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/runtime/drt_post_executor_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/runtime/local_tone_plan_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/runtime/diffusion_filter_plan_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/runtime/film_print_plan_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/runtime/film_grain_plan_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/runtime/film_grain_post_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/runtime/film_grain_negative_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/runtime/graph_compiler_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/runtime/renderer_metal_instantiate_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/runtime/result_content_key_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/runtime/runtime_invalidation_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/runtime/cached_versus_fresh_pixel_fixture_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/runtime/branch_join_plan_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/runtime/grade_lut_cache_test.cpp
  ${ALCEDO_TEST_ROOT}/edit/runtime/static_execution_plan_cache_test.cpp)
target_include_directories(GpuDagRawInputTest PUBLIC ${ALCEDO_INCLUDE_DIR}
  PRIVATE ${ALCEDO_TEST_ROOT}/edit/runtime ${ALCEDO_TEST_ROOT}/edit)
target_link_libraries(GpuDagRawInputTest PRIVATE GTest::gtest_main EditInput EditRuntime
  EditRuntimeFilm Image)
if(ALCEDO_METAL_ENABLED)
  target_link_libraries(GpuDagRawInputTest PRIVATE EditRuntimeMetal)
endif()
target_compile_definitions(GpuDagRawInputTest PRIVATE
  ALCEDO_RUNTIME_HEADER_ROOT="${ALCEDO_INCLUDE_DIR}/edit/runtime"
  ALCEDO_INPUT_HEADER_ROOT="${ALCEDO_INCLUDE_DIR}/edit/input"
  ALCEDO_CI_RAW_FIXTURE_ROOT="${ALCEDO_TEST_ROOT}/resources/sample_images/ci_rawfiles"
  ALCEDO_RASTER_FIXTURE_DIR="${ALCEDO_TEST_ROOT}/resources/raster")
# FilmGrainPlanLabTest compares the grain plan with grain__expected.bin of the lab evaluator, and
# reads the shipped bundle for the curves of the print stocks.
if(ALCEDO_FILM_PRINT_EXPECTED_DIR)
  target_compile_definitions(GpuDagRawInputTest PRIVATE
    ALCEDO_FILM_PRINT_EXPECTED_DIR="${ALCEDO_FILM_PRINT_EXPECTED_DIR}")
endif()
if(ALCEDO_FILM_PRINT_RESOURCE_DIR)
  target_compile_definitions(GpuDagRawInputTest PRIVATE
    ALCEDO_FILM_PRINT_RESOURCE_DIR="${ALCEDO_FILM_PRINT_RESOURCE_DIR}")
endif()
gtest_discover_tests(GpuDagRawInputTest TEST_PREFIX "GpuDagRawInputTest."
  PROPERTIES LABELS "ci_core_flow;edit;input")
alcedo_register_test_target(GpuDagRawInputTest edit)

# GPU DAG Phase G4: CUDA Develop Endpoint.
if(ALCEDO_CUDA_ENABLED)
  add_executable(GpuDagCudaDevelopTest
    ${ALCEDO_TEST_ROOT}/edit/runtime/cuda_develop_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/cuda_lens_calib_test.cpp)
  target_include_directories(GpuDagCudaDevelopTest PUBLIC ${ALCEDO_INCLUDE_DIR})
  target_link_libraries(GpuDagCudaDevelopTest PRIVATE GTest::gtest_main EditRuntimeCuda
    EditRuntimeLens EditInput DemosaicNet Image NnSafetensors opencv_imgproc Qt6::Gui)
  gtest_discover_tests(GpuDagCudaDevelopTest TEST_PREFIX "GpuDagCudaDevelopTest."
    PROPERTIES LABELS "gpu;edit;runtime")
  alcedo_register_test_target(GpuDagCudaDevelopTest gpu)
endif()
if(ALCEDO_CUDA_ENABLED)
  add_executable(GpuDagCudaPrimaryGradeTest
    ${ALCEDO_TEST_ROOT}/edit/runtime/cuda_primary_grade_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/cuda_multi_grade_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/cuda_lut_resource_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/cuda_scene_work_pair_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/cuda_preview_gpu_timing_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/cuda_preview_interactive_baseline_test.cpp)
  target_include_directories(GpuDagCudaPrimaryGradeTest PUBLIC ${ALCEDO_INCLUDE_DIR})
  target_link_libraries(GpuDagCudaPrimaryGradeTest PRIVATE GTest::gtest_main EditRuntimeCuda EditInput
    PreviewPerformance)
  target_compile_definitions(GpuDagCudaPrimaryGradeTest PRIVATE
    ALCEDO_NEIGHBOR_GRADE_EXPECTED_PIXEL_DIR="${ALCEDO_TEST_ROOT}/resources/expected_pixels/cuda_neighbor_grade"
    ALCEDO_CI_RAW_FIXTURE_ROOT="${ALCEDO_TEST_ROOT}/resources/sample_images/ci_rawfiles"
    ALCEDO_XTRANS_RAW_FIXTURE="${ALCEDO_TEST_ROOT}/resources/sample_images/raw/xtrans_edge/DSCF0019.RAF")
  # The DRT/Post Film Grain reads the 5207 grain data of the film stock bundle, as the product
  # does, from config/film_print next to the executable.
  if(ALCEDO_FILM_PRINT_RESOURCE_DIR)
    add_custom_command(TARGET GpuDagCudaPrimaryGradeTest POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
        "${ALCEDO_FILM_PRINT_RESOURCE_DIR}"
        "$<TARGET_FILE_DIR:GpuDagCudaPrimaryGradeTest>/config/film_print"
      VERBATIM)
  endif()
  gtest_discover_tests(GpuDagCudaPrimaryGradeTest TEST_PREFIX "GpuDagCudaPrimaryGradeTest."
    PROPERTIES LABELS "gpu;edit;runtime")
  alcedo_register_test_target(GpuDagCudaPrimaryGradeTest gpu)

  add_executable(GpuDagCudaDrtProductTest
    ${ALCEDO_TEST_ROOT}/edit/runtime/cuda_drt_product_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/cuda_drt_expected_output_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/cuda_diffusion_filter_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/cuda_film_grain_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/cuda_film_grain_negative_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/cuda_film_print_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/cuda_product_plan_cache_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/cuda_result_cache_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/cuda_product_scope_present_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/cuda_nm2_qualification_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/develop_camera_profile_import_test.cpp)
  target_include_directories(GpuDagCudaDrtProductTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
  # The frame presenter gets scope analysis from EditScope. This target must not link the legacy
  # pipeline (FramePresenterLinksScopeWithoutEditPipeline checks its link line).
  target_link_libraries(GpuDagCudaDrtProductTest PRIVATE
    GTest::gtest_main EditRuntimeCuda EditRuntimeFilm EditScope EditInput Image)
  target_compile_definitions(GpuDagCudaDrtProductTest PRIVATE
    ALCEDO_DRT_EXPECTED_PARAMETER_DIR="${ALCEDO_TEST_ROOT}/resources/expected_parameters/drt")
  # The film print cases read the resources from config/film_print next to the executable, as the
  # product does. They are not in Git, so with no resource directory these cases skip.
  if(ALCEDO_FILM_PRINT_RESOURCE_DIR)
    add_custom_command(TARGET GpuDagCudaDrtProductTest POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
        "${ALCEDO_FILM_PRINT_RESOURCE_DIR}"
        "$<TARGET_FILE_DIR:GpuDagCudaDrtProductTest>/config/film_print"
      VERBATIM)
  endif()
  if(ALCEDO_FILM_PRINT_EXPECTED_DIR)
    target_compile_definitions(GpuDagCudaDrtProductTest PRIVATE
      ALCEDO_FILM_PRINT_EXPECTED_DIR="${ALCEDO_FILM_PRINT_EXPECTED_DIR}")
  endif()
  gtest_discover_tests(GpuDagCudaDrtProductTest TEST_PREFIX "GpuDagCudaDrtProductTest."
    PROPERTIES LABELS "gpu;edit;runtime;product")
  alcedo_register_test_target(GpuDagCudaDrtProductTest gpu)

  # Raster input through the CUDA develop graph: LinearizeRaster, DisplayToAp1, cache behavior.
  add_executable(GpuDagCudaRasterDevelopTest
    ${ALCEDO_TEST_ROOT}/edit/runtime/cuda_raster_develop_test.cpp)
  target_include_directories(GpuDagCudaRasterDevelopTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
  target_link_libraries(GpuDagCudaRasterDevelopTest PRIVATE
    GTest::gtest_main EditRuntimeCuda EditInput Image PreviewPerformance)
  target_compile_definitions(GpuDagCudaRasterDevelopTest PRIVATE
    ALCEDO_RASTER_FIXTURE_DIR="${ALCEDO_TEST_ROOT}/resources/raster")
  gtest_discover_tests(GpuDagCudaRasterDevelopTest TEST_PREFIX "GpuDagCudaRasterDevelopTest."
    PROPERTIES LABELS "gpu;edit;runtime;raster")
  alcedo_register_test_target(GpuDagCudaRasterDevelopTest gpu)

  # CUDA DisplayToAp1 kernels against OpenColorIO 2.5.1 (raster input). Only test targets link
  # OpenColorIO.
  add_executable(GpuDagCudaDisplayToAp1Test
    ${ALCEDO_TEST_ROOT}/edit/runtime/cuda_display_to_ap1_test.cpp)
  target_include_directories(GpuDagCudaDisplayToAp1Test PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
  target_link_libraries(GpuDagCudaDisplayToAp1Test PRIVATE
    GTest::gtest_main EditRuntimeCuda EditRuntimeDrt Image OpenColorIO::OpenColorIO)
  gtest_discover_tests(GpuDagCudaDisplayToAp1Test TEST_PREFIX "GpuDagCudaDisplayToAp1Test."
    PROPERTIES LABELS "gpu;edit;runtime;color")
  alcedo_register_test_target(GpuDagCudaDisplayToAp1Test gpu)

  # Geometry panel render requests through PipelineScheduler and the executor (G10.1).
  add_executable(GpuDagCudaDocumentGeometryRequestTest
    ${ALCEDO_TEST_ROOT}/edit/runtime/cuda_document_geometry_request_test.cpp)
  target_include_directories(GpuDagCudaDocumentGeometryRequestTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
  target_link_libraries(GpuDagCudaDocumentGeometryRequestTest PRIVATE
    GTest::gtest_main EditRuntimeCuda EditInput Image EditPipeline PipelineScheduler)
  gtest_discover_tests(GpuDagCudaDocumentGeometryRequestTest
    TEST_PREFIX "GpuDagCudaDocumentGeometryRequestTest."
    PROPERTIES LABELS "gpu;edit;runtime;product")
  alcedo_register_test_target(GpuDagCudaDocumentGeometryRequestTest gpu)

  add_executable(GpuDagCudaMaskTest
    ${ALCEDO_TEST_ROOT}/edit/runtime/cuda_mask_test.cpp)
  target_include_directories(GpuDagCudaMaskTest PUBLIC ${ALCEDO_INCLUDE_DIR})
  target_link_libraries(GpuDagCudaMaskTest PRIVATE GTest::gtest_main EditRuntimeCuda EditInput)
  gtest_discover_tests(GpuDagCudaMaskTest TEST_PREFIX "GpuDagCudaMaskTest."
    PROPERTIES LABELS "gpu;edit;runtime;mask")
  alcedo_register_test_target(GpuDagCudaMaskTest gpu)

  add_executable(GpuDagCudaWorkspaceTest
    ${ALCEDO_TEST_ROOT}/edit/runtime/parameter_arena_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/transient_and_cache_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/transient_buffer_arena_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/texture_lease_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/graph_image_cache_test.cpp)
  target_include_directories(GpuDagCudaWorkspaceTest PUBLIC ${ALCEDO_INCLUDE_DIR})
  target_link_libraries(GpuDagCudaWorkspaceTest PRIVATE GTest::gtest_main EditRuntimeCuda)
  gtest_discover_tests(GpuDagCudaWorkspaceTest TEST_PREFIX "GpuDagCudaWorkspaceTest."
    PROPERTIES LABELS "gpu;edit;runtime")
  alcedo_register_test_target(GpuDagCudaWorkspaceTest gpu)
endif()

if(ALCEDO_METAL_ENABLED)
  add_executable(GpuDagMetalWorkspaceTest
    ${ALCEDO_TEST_ROOT}/edit/runtime/metal_workspace_test.cpp)
  target_include_directories(GpuDagMetalWorkspaceTest PUBLIC ${ALCEDO_INCLUDE_DIR})
  target_link_libraries(GpuDagMetalWorkspaceTest PRIVATE GTest::gtest_main EditRuntimeMetal)
  target_compile_definitions(GpuDagMetalWorkspaceTest PRIVATE
    ALCEDO_METAL_UTILS_METALLIB_PATH="${METAL_UTILS_METALLIB}")
  add_dependencies(GpuDagMetalWorkspaceTest MetalUtilsShaders)
  gtest_discover_tests(GpuDagMetalWorkspaceTest TEST_PREFIX "GpuDagMetalWorkspaceTest."
    PROPERTIES LABELS "gpu;edit;runtime;metal")
  alcedo_register_test_target(GpuDagMetalWorkspaceTest gpu ci_metal)

  add_executable(GpuDagMetalDevelopTest
    ${ALCEDO_TEST_ROOT}/edit/runtime/metal_develop_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/metal_lens_calib_test.cpp)
  target_include_directories(GpuDagMetalDevelopTest PUBLIC ${ALCEDO_INCLUDE_DIR})
  target_link_libraries(GpuDagMetalDevelopTest PRIVATE
    GTest::gtest_main EditRuntimeMetal EditRuntimeLens EditInput RawProcessorOp MetalDemosaicNetEntry Image
    NnSafetensors opencv_imgproc Qt6::Gui)
  target_compile_definitions(GpuDagMetalDevelopTest PRIVATE
    ALCEDO_METAL_NEURAL_EXPECTED_PIXEL_DIR="${ALCEDO_TEST_ROOT}/resources/expected_pixels/metal_neural_develop"
    ALCEDO_METAL_TO_LINEAR_REF_METALLIB_PATH="${METAL_TO_LINEAR_REF_METALLIB}"
    ALCEDO_METAL_GEOMETRY_RESAMPLE_METALLIB_PATH="${METAL_GEOMETRY_RESAMPLE_METALLIB}"
    ALCEDO_METAL_CAMERA_COLOR_METALLIB_PATH="${METAL_CAMERA_COLOR_METALLIB}")
  add_dependencies(GpuDagMetalDevelopTest GpuDagMetalShaders RawProcessorOpMetalShaders)
  gtest_discover_tests(GpuDagMetalDevelopTest TEST_PREFIX "GpuDagMetalDevelopTest."
    PROPERTIES LABELS "gpu;edit;runtime;metal")
  alcedo_register_test_target(GpuDagMetalDevelopTest gpu ci_metal)

  add_executable(GpuDagMetalGradeTest
    ${ALCEDO_TEST_ROOT}/edit/runtime/metal_grade_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/metal_llf_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/metal_mask_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/metal_multi_grade_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/metal_lut_resource_test.cpp)
  target_include_directories(GpuDagMetalGradeTest PUBLIC ${ALCEDO_INCLUDE_DIR})
  target_link_libraries(GpuDagMetalGradeTest PRIVATE
    GTest::gtest_main EditRuntimeMetal EditInput RawProcessorOp MetalDemosaicNetEntry)
  target_compile_definitions(GpuDagMetalGradeTest PRIVATE
    ALCEDO_METAL_PRIMARY_GRADE_METALLIB_PATH="${METAL_PRIMARY_GRADE_METALLIB}"
    ALCEDO_METAL_LOCAL_TONE_METALLIB_PATH="${METAL_LOCAL_TONE_METALLIB}"
    ALCEDO_METAL_MASK_METALLIB_PATH="${METAL_MASK_METALLIB}")
  add_dependencies(GpuDagMetalGradeTest GpuDagMetalShaders)
  # The DRT/Post Film Grain reads the 5207 grain data of the film stock bundle, as the product
  # does, from config/film_print next to the executable.
  if(ALCEDO_FILM_PRINT_RESOURCE_DIR)
    add_custom_command(TARGET GpuDagMetalGradeTest POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
        "${ALCEDO_FILM_PRINT_RESOURCE_DIR}"
        "$<TARGET_FILE_DIR:GpuDagMetalGradeTest>/config/film_print"
      VERBATIM)
  endif()
  gtest_discover_tests(GpuDagMetalGradeTest TEST_PREFIX "GpuDagMetalGradeTest."
    PROPERTIES LABELS "gpu;edit;runtime;metal")
  alcedo_register_test_target(GpuDagMetalGradeTest gpu ci_metal)

  add_executable(GpuDagMetalDrtTest
    ${ALCEDO_TEST_ROOT}/edit/runtime/metal_drt_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/metal_diffusion_filter_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/metal_film_grain_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/metal_film_grain_negative_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/metal_film_print_test.cpp)
  target_include_directories(GpuDagMetalDrtTest PUBLIC ${ALCEDO_INCLUDE_DIR})
  target_link_libraries(GpuDagMetalDrtTest PRIVATE
    GTest::gtest_main EditRuntimeMetal EditRuntimeFilm EditInput RawProcessorOp
    MetalDemosaicNetEntry)
  target_compile_definitions(GpuDagMetalDrtTest PRIVATE
    ALCEDO_METAL_DRT_METALLIB_PATH="${METAL_DRT_METALLIB}"
    ALCEDO_DRT_EXPECTED_PARAMETER_DIR="${ALCEDO_TEST_ROOT}/resources/expected_parameters/drt")
  add_dependencies(GpuDagMetalDrtTest GpuDagMetalShaders)
  # The film print cases read the resources from config/film_print next to the executable, as the
  # product does. They are not in Git, so with no resource directory these cases skip.
  if(ALCEDO_FILM_PRINT_RESOURCE_DIR)
    add_custom_command(TARGET GpuDagMetalDrtTest POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
        "${ALCEDO_FILM_PRINT_RESOURCE_DIR}"
        "$<TARGET_FILE_DIR:GpuDagMetalDrtTest>/config/film_print"
      VERBATIM)
  endif()
  if(ALCEDO_FILM_PRINT_EXPECTED_DIR)
    target_compile_definitions(GpuDagMetalDrtTest PRIVATE
      ALCEDO_FILM_PRINT_EXPECTED_DIR="${ALCEDO_FILM_PRINT_EXPECTED_DIR}")
  endif()
  gtest_discover_tests(GpuDagMetalDrtTest TEST_PREFIX "GpuDagMetalDrtTest."
    PROPERTIES LABELS "gpu;edit;runtime;metal")
  alcedo_register_test_target(GpuDagMetalDrtTest gpu ci_metal)

  # Metal DisplayToAp1 kernels against OpenColorIO 2.5.1 (raster input). Only test targets link
  # OpenColorIO.
  add_executable(GpuDagMetalDisplayToAp1Test
    ${ALCEDO_TEST_ROOT}/edit/runtime/metal_display_to_ap1_test.cpp)
  target_include_directories(GpuDagMetalDisplayToAp1Test PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
  target_link_libraries(GpuDagMetalDisplayToAp1Test PRIVATE
    GTest::gtest_main EditRuntimeMetal EditRuntimeDrt Image OpenColorIO::OpenColorIO)
  add_dependencies(GpuDagMetalDisplayToAp1Test GpuDagMetalShaders)
  gtest_discover_tests(GpuDagMetalDisplayToAp1Test TEST_PREFIX "GpuDagMetalDisplayToAp1Test."
    PROPERTIES LABELS "gpu;edit;runtime;metal;color")
  alcedo_register_test_target(GpuDagMetalDisplayToAp1Test gpu ci_metal)

  # Raster input through the Metal develop graph: LinearizeRaster, DisplayToAp1, cache behavior.
  add_executable(GpuDagMetalRasterDevelopTest
    ${ALCEDO_TEST_ROOT}/edit/runtime/metal_raster_develop_test.cpp)
  target_include_directories(GpuDagMetalRasterDevelopTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
  target_link_libraries(GpuDagMetalRasterDevelopTest PRIVATE
    GTest::gtest_main EditRuntimeMetal EditInput Image)
  target_compile_definitions(GpuDagMetalRasterDevelopTest PRIVATE
    ALCEDO_RASTER_FIXTURE_DIR="${ALCEDO_TEST_ROOT}/resources/raster")
  add_dependencies(GpuDagMetalRasterDevelopTest GpuDagMetalShaders)
  gtest_discover_tests(GpuDagMetalRasterDevelopTest TEST_PREFIX "GpuDagMetalRasterDevelopTest."
    PROPERTIES LABELS "gpu;edit;runtime;metal;raster")
  alcedo_register_test_target(GpuDagMetalRasterDevelopTest gpu ci_metal)

  add_executable(GpuDagMetalRendererTest
    ${ALCEDO_TEST_ROOT}/edit/runtime/metal_renderer_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/metal_nm2_qualification_test.cpp)
  target_include_directories(GpuDagMetalRendererTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
  target_link_libraries(GpuDagMetalRendererTest PRIVATE
    GTest::gtest_main EditRuntimeMetal EditPipeline EditInput RawProcessorOp MetalDemosaicNetEntry)
  target_compile_definitions(GpuDagMetalRendererTest PRIVATE
    ALCEDO_METAL_DRT_METALLIB_PATH="${METAL_DRT_METALLIB}")
  add_dependencies(GpuDagMetalRendererTest GpuDagMetalShaders)
  gtest_discover_tests(GpuDagMetalRendererTest TEST_PREFIX "GpuDagMetalRendererTest."
    PROPERTIES LABELS "gpu;edit;runtime;metal")
  alcedo_register_test_target(GpuDagMetalRendererTest gpu ci_metal)

  # Local bisection tool: render one RAW through the Metal DAG and dump PNG/PFM.
  add_executable(DagRawDump
    ${ALCEDO_TEST_ROOT}/edit/runtime/dag_raw_dump_main.cpp)
  target_include_directories(DagRawDump PUBLIC ${ALCEDO_INCLUDE_DIR})
  target_link_libraries(DagRawDump PRIVATE
    EditRuntimeMetal EditPipeline EditInput RawProcessorOp MetalDemosaicNetEntry
    Image opencv_imgproc opencv_imgcodecs Qt6::Gui)
  add_dependencies(DagRawDump GpuDagMetalShaders RawProcessorOpMetalShaders)
endif()

if(ALCEDO_OPENCL_ENABLED)
  add_executable(GpuDagOpenClWorkspaceTest
    ${ALCEDO_TEST_ROOT}/edit/runtime/opencl_workspace_test.cpp)
  target_include_directories(GpuDagOpenClWorkspaceTest PUBLIC ${ALCEDO_INCLUDE_DIR})
  target_link_libraries(GpuDagOpenClWorkspaceTest PRIVATE
    GTest::gtest_main EditRuntimeOpenCl OpenClProgramLibrary)
  target_compile_definitions(GpuDagOpenClWorkspaceTest PRIVATE
    ALCEDO_RUNTIME_HEADER_ROOT="${ALCEDO_INCLUDE_DIR}/edit/runtime"
    ALCEDO_OPENCL_SHADER_SOURCE_ROOT="${ALCEDO_SRC_DIR}")
  gtest_discover_tests(GpuDagOpenClWorkspaceTest TEST_PREFIX "GpuDagOpenClWorkspaceTest."
    PROPERTIES LABELS "gpu;edit;runtime;opencl")
  alcedo_register_test_target(GpuDagOpenClWorkspaceTest gpu)

  add_executable(GpuDagOpenClDevelopTest
    ${ALCEDO_TEST_ROOT}/edit/runtime/opencl_develop_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/opencl_lens_calib_test.cpp)
  target_include_directories(GpuDagOpenClDevelopTest PUBLIC ${ALCEDO_INCLUDE_DIR})
  target_link_libraries(GpuDagOpenClDevelopTest PRIVATE
    GTest::gtest_main EditRuntimeOpenCl EditInput RawProcessorOp OpenClDemosaicNet
    OpenClProgramLibrary Image NnSafetensors opencv_imgproc Qt6::Gui)
  target_compile_definitions(GpuDagOpenClDevelopTest PRIVATE
    ALCEDO_OPENCL_SHADER_SOURCE_ROOT="${ALCEDO_SRC_DIR}"
    ALCEDO_DEMOASICNET_MODEL_DIR="${CMAKE_SOURCE_DIR}/alcedo_studio/src/config/models"
    ALCEDO_TEST_IMAGE_ROOT="${ALCEDO_TEST_ROOT}/resources/sample_images")
  gtest_discover_tests(GpuDagOpenClDevelopTest TEST_PREFIX "GpuDagOpenClDevelopTest."
    PROPERTIES LABELS "gpu;edit;runtime;opencl")
  alcedo_register_test_target(GpuDagOpenClDevelopTest gpu)

  add_executable(GpuDagOpenClGradeTest
    ${ALCEDO_TEST_ROOT}/edit/runtime/opencl_grade_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/opencl_diffusion_filter_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/opencl_film_grain_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/opencl_film_grain_negative_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/opencl_film_print_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/opencl_mask_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/opencl_multi_grade_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/opencl_lut_resource_test.cpp)
  target_include_directories(GpuDagOpenClGradeTest PUBLIC ${ALCEDO_INCLUDE_DIR})
  target_link_libraries(GpuDagOpenClGradeTest PRIVATE
    GTest::gtest_main EditRuntimeOpenCl EditRuntimeFilm EditInput OpenClProgramLibrary)
  # OpenClFilmGrainPostTest compares the standard deviation of the grain with the CUDA pass.
  if(ALCEDO_CUDA_ENABLED)
    target_link_libraries(GpuDagOpenClGradeTest PRIVATE EditRuntimeCuda)
    target_compile_definitions(GpuDagOpenClGradeTest PRIVATE HAVE_CUDA)
  endif()
  target_compile_definitions(GpuDagOpenClGradeTest PRIVATE
    ALCEDO_OPENCL_SHADER_SOURCE_ROOT="${ALCEDO_SRC_DIR}")
  # The film print cases read the resources from config/film_print next to the executable, as the
  # product does. They are not in Git, so with no resource directory these cases skip.
  if(ALCEDO_FILM_PRINT_RESOURCE_DIR)
    add_custom_command(TARGET GpuDagOpenClGradeTest POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
        "${ALCEDO_FILM_PRINT_RESOURCE_DIR}"
        "$<TARGET_FILE_DIR:GpuDagOpenClGradeTest>/config/film_print"
      VERBATIM)
  endif()
  if(ALCEDO_FILM_PRINT_EXPECTED_DIR)
    target_compile_definitions(GpuDagOpenClGradeTest PRIVATE
      ALCEDO_FILM_PRINT_EXPECTED_DIR="${ALCEDO_FILM_PRINT_EXPECTED_DIR}")
  endif()
  gtest_discover_tests(GpuDagOpenClGradeTest TEST_PREFIX "GpuDagOpenClGradeTest."
    PROPERTIES LABELS "gpu;edit;runtime;opencl")
  alcedo_register_test_target(GpuDagOpenClGradeTest gpu)

  # Raster input through the OpenCL develop graph: LinearizeRaster, DisplayToAp1, cache behavior.
  add_executable(GpuDagOpenClRasterDevelopTest
    ${ALCEDO_TEST_ROOT}/edit/runtime/opencl_raster_develop_test.cpp)
  target_include_directories(GpuDagOpenClRasterDevelopTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
  target_link_libraries(GpuDagOpenClRasterDevelopTest PRIVATE
    GTest::gtest_main EditRuntimeOpenCl EditInput Image OpenClProgramLibrary)
  target_compile_definitions(GpuDagOpenClRasterDevelopTest PRIVATE
    ALCEDO_RASTER_FIXTURE_DIR="${ALCEDO_TEST_ROOT}/resources/raster")
  gtest_discover_tests(GpuDagOpenClRasterDevelopTest TEST_PREFIX "GpuDagOpenClRasterDevelopTest."
    PROPERTIES LABELS "gpu;edit;runtime;opencl;raster")
  alcedo_register_test_target(GpuDagOpenClRasterDevelopTest gpu)

  # OpenCL DisplayToAp1 kernels against OpenColorIO 2.5.1 (raster input). Only test targets link
  # OpenColorIO.
  add_executable(GpuDagOpenClDisplayToAp1Test
    ${ALCEDO_TEST_ROOT}/edit/runtime/opencl_display_to_ap1_test.cpp)
  target_include_directories(GpuDagOpenClDisplayToAp1Test PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
  target_link_libraries(GpuDagOpenClDisplayToAp1Test PRIVATE
    GTest::gtest_main EditRuntimeOpenCl EditRuntimeDrt OpenClProgramLibrary Image
    OpenColorIO::OpenColorIO)
  gtest_discover_tests(GpuDagOpenClDisplayToAp1Test TEST_PREFIX "GpuDagOpenClDisplayToAp1Test."
    PROPERTIES LABELS "gpu;edit;runtime;opencl;color")
  alcedo_register_test_target(GpuDagOpenClDisplayToAp1Test gpu)

  add_executable(GpuDagOpenClDrtProductTest
    ${ALCEDO_TEST_ROOT}/edit/runtime/opencl_drt_product_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/opencl_drt_parameter_bytes_test.cpp
    ${ALCEDO_TEST_ROOT}/edit/runtime/opencl_nm2_qualification_test.cpp)
  target_include_directories(GpuDagOpenClDrtProductTest PUBLIC ${ALCEDO_INCLUDE_DIR} ${ALCEDO_TEST_DIR})
  target_link_libraries(GpuDagOpenClDrtProductTest PRIVATE
    GTest::gtest_main EditRuntimeOpenCl EditScope EditInput RawProcessorOp
    OpenClDemosaicNet OpenClProgramLibrary Image)
  target_compile_definitions(GpuDagOpenClDrtProductTest PRIVATE
    ALCEDO_OPENCL_SHADER_SOURCE_ROOT="${ALCEDO_SRC_DIR}"
    ALCEDO_DRT_EXPECTED_PARAMETER_DIR="${ALCEDO_TEST_ROOT}/resources/expected_parameters/drt")
  if(ALCEDO_CUDA_ENABLED)
    target_link_libraries(GpuDagOpenClDrtProductTest PRIVATE EditRuntimeCuda)
    target_compile_definitions(GpuDagOpenClDrtProductTest PRIVATE HAVE_CUDA)
  endif()
  target_link_libraries(GpuDagOpenClDrtProductTest PRIVATE EditRuntimeFilm)
  if(ALCEDO_FILM_PRINT_RESOURCE_DIR)
    add_custom_command(TARGET GpuDagOpenClDrtProductTest POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
        "${ALCEDO_FILM_PRINT_RESOURCE_DIR}"
        "$<TARGET_FILE_DIR:GpuDagOpenClDrtProductTest>/config/film_print"
      VERBATIM)
  endif()
  gtest_discover_tests(GpuDagOpenClDrtProductTest TEST_PREFIX "GpuDagOpenClDrtProductTest."
    PROPERTIES LABELS "gpu;edit;runtime;opencl;product")
  alcedo_register_test_target(GpuDagOpenClDrtProductTest gpu)
endif()

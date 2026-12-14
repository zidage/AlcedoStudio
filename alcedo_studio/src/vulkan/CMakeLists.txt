# Vulkan target ownership (#1036). The targets exist only when ALCEDO_ENABLE_VULKAN is ON.
if(NOT ALCEDO_VULKAN_ENABLED)
    return()
endif()

# Slang kernel build rule (plan section 4.3). The build folder of the kernel modules and their
# inventories; VulkanShaderModuleRegistry reads it when no packaged kernel folder exists.
include("${ALCEDO_SRC_ROOT}/cmake/AlcedoSlangKernels.cmake")
alcedo_find_slang_tools()
set(ALCEDO_VULKAN_KERNEL_BUILD_ROOT "${CMAKE_BINARY_DIR}/shaders/vulkan"
    CACHE INTERNAL "Build folder of the Vulkan kernel modules")

# AlcedoVulkanKernels collects every kernel group. A target that runs kernels from the build
# folder (tests, alcedo-gpu-check, the application) depends on it.
add_custom_target(AlcedoVulkanKernels)
alcedo_add_slang_kernels(AlcedoVulkanKernels
    GROUP test_fill
    SOURCE "${ALCEDO_SRC_ROOT}/vulkan/shader/test_fill.slang"
    KERNELS test_fill test_fill_image
)
# Phase VK3: the check kernels of the shared color math, and the crop and bilinear resize of the
# Develop pass. A kernel includes the shared headers by their paths under src/include and src/.
alcedo_add_slang_kernels(AlcedoVulkanKernels
    GROUP color_math_check
    SOURCE "${ALCEDO_SRC_ROOT}/edit/runtime/vulkan/shader/color_math_check.slang"
    KERNELS color_math_check_transfer color_math_check_color
    INCLUDE_DIRS "${ALCEDO_INCLUDE_ROOT}" "${ALCEDO_SRC_ROOT}"
)
alcedo_add_slang_kernels(AlcedoVulkanKernels
    GROUP geometry_utils
    SOURCE "${ALCEDO_SRC_ROOT}/vulkan/shader/geometry_utils.slang"
    KERNELS geometry_crop_resize_linear
)

# Phase VK4: the RAW operators before the highlight reconstruction, the forms of the OpenCL
# programs raw_processor_core, raw_processor_xtrans, and the pack kernels of
# raw_processor_cvt_ref_space.
set(_alcedo_vulkan_raw_shader_dir "${ALCEDO_SRC_ROOT}/decoders/processor/operators/gpu/vulkan_shader")
alcedo_add_slang_kernels(AlcedoVulkanKernels
    GROUP raw_core
    SOURCE "${_alcedo_vulkan_raw_shader_dir}/raw_core.slang"
    KERNELS linearize_rgb to_linear_ref_u16_to_f32 cfa_clamp01_f32
)
# The LMMSE Bayer demosaic (Zhang and Wu, 2005), written from the paper: the CFA code in place,
# the difference words, and the two output kernels.
alcedo_add_slang_kernels(AlcedoVulkanKernels
    GROUP demosaic_lmmse
    SOURCE "${_alcedo_vulkan_raw_shader_dir}/demosaic_lmmse.slang"
    KERNELS lmmse_encode_cfa lmmse_estimate_difference lmmse_pack_crop_inverse_orient
            lmmse_rgb_planes
)
# The highlight reconstruction by a local censored Gaussian estimate (#1275), written from the
# paper of Zhang and Brainard (2004): the cell moments, the two pyramids, and the reconstruction.
alcedo_add_slang_kernels(AlcedoVulkanKernels
    GROUP highlight_censored_gaussian
    SOURCE "${_alcedo_vulkan_raw_shader_dir}/highlight_censored_gaussian.slang"
    KERNELS hcg_cell_statistics hcg_reduce hcg_combine hcg_reconstruct_pack
    INCLUDE_DIRS "${ALCEDO_SRC_ROOT}"
)
alcedo_add_slang_kernels(AlcedoVulkanKernels
    GROUP xtrans_interpolate
    SOURCE "${_alcedo_vulkan_raw_shader_dir}/xtrans_interpolate.slang"
    KERNELS xtrans_green xtrans_rgba
)
alcedo_add_slang_kernels(AlcedoVulkanKernels
    GROUP raw_pack
    SOURCE "${_alcedo_vulkan_raw_shader_dir}/raw_pack.slang"
    KERNELS pack_planes_crop_inverse_orient copy_rgba_crop_inverse_orient
)

# Phase VK5: the DNG WarpRectilinear kernel of the OpenCL program opencl_dag_geometry_camera and
# the lens calibration (OpenCL program edit_geometry_lens_calib). The opposed highlight
# reconstruction of VK5 is archived (opposed_highlight_reconstruction in the legacy archive).
alcedo_add_slang_kernels(AlcedoVulkanKernels
    GROUP dng_warp
    SOURCE "${ALCEDO_SRC_ROOT}/edit/runtime/vulkan/shader/dng_warp.slang"
    KERNELS warp_rectilinear_rgba32f
)
alcedo_add_slang_kernels(AlcedoVulkanKernels
    GROUP lens_calib
    SOURCE "${ALCEDO_SRC_ROOT}/edit/runtime/lens/vulkan/shader/lens_calib.slang"
    KERNELS edit_geometry_lens_vignetting_rgba32f edit_geometry_lens_warp_rgba32f
    INCLUDE_DIRS "${ALCEDO_SRC_ROOT}"
)

# Phase VK7: the geometry resample and the camera color (OpenCL program
# opencl_dag_geometry_camera), and the raster input kernels (opencl_dag_display_to_ap1). They
# include the shared color headers under src/include.
alcedo_add_slang_kernels(AlcedoVulkanKernels
    GROUP geometry_camera
    SOURCE "${ALCEDO_SRC_ROOT}/edit/runtime/vulkan/shader/geometry_camera.slang"
    KERNELS geometry_resample_rgba32f camera_color_acescc
    INCLUDE_DIRS "${ALCEDO_INCLUDE_ROOT}" "${ALCEDO_SRC_ROOT}"
)
alcedo_add_slang_kernels(AlcedoVulkanKernels
    GROUP display_to_ap1
    SOURCE "${ALCEDO_SRC_ROOT}/edit/runtime/vulkan/shader/display_to_ap1.slang"
    KERNELS linearize_raster_rgba display_to_ap1_acescc display_to_ap0_linear
    INCLUDE_DIRS "${ALCEDO_INCLUDE_ROOT}" "${ALCEDO_SRC_ROOT}"
)

# Phase VK8: the point kernels of the Color Grade (OpenCL program opencl_dag_primary_grade).
alcedo_add_slang_kernels(AlcedoVulkanKernels
    GROUP primary_grade
    SOURCE "${ALCEDO_SRC_ROOT}/edit/runtime/vulkan/shader/primary_grade.slang"
    KERNELS primary_grade_pointwise_scene_rgba32f primary_grade_curve_input_histogram
            primary_grade_point_sample
    INCLUDE_DIRS "${ALCEDO_INCLUDE_ROOT}" "${ALCEDO_SRC_ROOT}"
)

# Phase VK9: the neighborhood kernels of the same OpenCL program (primary_grade_neighbor.cl) for
# Halation.
alcedo_add_slang_kernels(AlcedoVulkanKernels
    GROUP primary_grade_neighbor
    SOURCE "${ALCEDO_SRC_ROOT}/edit/runtime/vulkan/shader/primary_grade_neighbor.slang"
    KERNELS primary_grade_neighbor_blur_h_scene_rgba32f primary_grade_neighbor_apply_v_scene_rgba32f
    INCLUDE_DIRS "${ALCEDO_SRC_ROOT}"
)

# #1492: Sharpen of a Color Grade and of the DRT/Post finish.
alcedo_add_slang_kernels(AlcedoVulkanKernels
    GROUP sharpen
    SOURCE "${ALCEDO_SRC_ROOT}/edit/runtime/vulkan/shader/sharpen.slang"
    KERNELS sharpen_blur_h sharpen_apply
    INCLUDE_DIRS "${ALCEDO_INCLUDE_ROOT}" "${ALCEDO_SRC_ROOT}"
)

# #1493, #1530: Clarity of a Color Grade and of the DRT/Post finish.
alcedo_add_slang_kernels(AlcedoVulkanKernels
    GROUP clarity
    SOURCE "${ALCEDO_SRC_ROOT}/edit/runtime/vulkan/shader/clarity.slang"
    KERNELS clarity_signal clarity_band clarity_gain clarity_texture clarity_expand clarity_correct
            clarity_apply
    INCLUDE_DIRS "${ALCEDO_INCLUDE_ROOT}" "${ALCEDO_SRC_ROOT}"
)

# Phase VK10: the Local Laplacian stage of the Color Grade (OpenCL program opencl_dag_local_tone,
# local_tone.cl) and three plane kernels on device addresses.
alcedo_add_slang_kernels(AlcedoVulkanKernels
    GROUP local_tone
    SOURCE "${ALCEDO_SRC_ROOT}/edit/runtime/vulkan/shader/local_tone.slang"
    KERNELS local_tone_extract_scene local_tone_extract_reference_scene local_tone_pyr_down
            local_tone_remap local_tone_select local_tone_collapse local_tone_apply_scene
            local_tone_fill_zero local_tone_copy_image_to_plane local_tone_copy_plane_to_image
    INCLUDE_DIRS "${ALCEDO_INCLUDE_ROOT}" "${ALCEDO_SRC_ROOT}"
)

# Phase VK11: MaskEvaluate, MaskUnion, and the coverage displays of a Color Grade Mask (OpenCL
# program opencl_dag_mask, mask.cl), and the AI Mask Feather and Expand (opencl_dag_ai_mask_coverage,
# ai_mask_coverage.cl).
alcedo_add_slang_kernels(AlcedoVulkanKernels
    GROUP mask
    SOURCE "${ALCEDO_SRC_ROOT}/edit/runtime/vulkan/shader/mask.slang"
    KERNELS mask_analytic_r8 mask_raster_r8 mask_raster_rgba32f mask_fill_zero_r8
            mask_union_max_r8 mask_value_display_rgba32f
    INCLUDE_DIRS "${ALCEDO_INCLUDE_ROOT}" "${ALCEDO_SRC_ROOT}"
)
alcedo_add_slang_kernels(AlcedoVulkanKernels
    GROUP ai_mask_coverage
    SOURCE "${ALCEDO_SRC_ROOT}/edit/runtime/vulkan/shader/ai_mask_coverage.slang"
    KERNELS ai_mask_morphology_r8 ai_mask_feather_rows_r32f ai_mask_feather_columns_r8
)

# Phase VK12: the DiffusionFilter and the display transform of the DRT (ACES 2.0 and ALDRT).
alcedo_add_slang_kernels(AlcedoVulkanKernels
    GROUP diffusion_filter
    SOURCE "${ALCEDO_SRC_ROOT}/edit/runtime/vulkan/shader/diffusion_filter.slang"
    KERNELS diffusion_filter_decode_scene_rgba32f diffusion_filter_reduce_boost
            diffusion_filter_downsample diffusion_filter_upsample_accumulate
            diffusion_filter_mix_scene_rgba32f
    INCLUDE_DIRS "${ALCEDO_INCLUDE_ROOT}" "${ALCEDO_SRC_ROOT}"
)
alcedo_add_slang_kernels(AlcedoVulkanKernels
    GROUP drt
    SOURCE "${ALCEDO_SRC_ROOT}/edit/runtime/vulkan/shader/drt.slang"
    KERNELS drt_display_scene_rgba32f
    INCLUDE_DIRS "${ALCEDO_INCLUDE_ROOT}" "${ALCEDO_SRC_ROOT}"
)

# Phase VK13: the film print of a print and a colour reversal film on the light table (OpenCL
# program opencl_dag_film_print: film_print.cl with the point stages of film_print_math.h).
alcedo_add_slang_kernels(AlcedoVulkanKernels
    GROUP film_print
    SOURCE "${ALCEDO_SRC_ROOT}/edit/runtime/vulkan/shader/film_print.slang"
    KERNELS film_print_exposure film_print_first_amounts film_print_halation_first_amounts
            film_print_reduced_first_amounts film_print_step_half_size film_print_step_to_reduced
            film_print_step_vertical film_print_blur_horizontal film_print_blur_vertical
            film_print_blur_vertical_to_image film_print_spread_vertical film_print_box_reduce
            film_print_amounts_reduce film_print_canvas_reduce film_print_display
            film_print_display_grain
    INCLUDE_DIRS "${ALCEDO_INCLUDE_ROOT}" "${ALCEDO_SRC_ROOT}"
)

# Phase VK14: FP6 of print material Negative Scan with its prescan (OpenCL film_print_scan.cl in the
# DRT program, the prescan passes of film_print.cl), and the film grain (film_grain_post.cl,
# film_grain_negative.cl). film_print_display_grain of the group film_print is phase VK14 too.
alcedo_add_slang_kernels(AlcedoVulkanKernels
    GROUP film_print_scan
    SOURCE "${ALCEDO_SRC_ROOT}/edit/runtime/vulkan/shader/film_print_scan.slang"
    KERNELS film_print_scan_prescan_rows film_print_scan_prescan_columns film_print_scan_display
            film_print_scan_display_grain
    INCLUDE_DIRS "${ALCEDO_INCLUDE_ROOT}" "${ALCEDO_SRC_ROOT}"
)
alcedo_add_slang_kernels(AlcedoVulkanKernels
    GROUP film_grain
    SOURCE "${ALCEDO_SRC_ROOT}/edit/runtime/vulkan/shader/film_grain.slang"
    KERNELS film_grain_post_rgba32f film_grain_negative_amounts
    INCLUDE_DIRS "${ALCEDO_INCLUDE_ROOT}" "${ALCEDO_SRC_ROOT}"
)

# Phase VK15: the neural network layers, the forms of the OpenCL conv kernels of
# demosaicnet_conv.cl. Two groups with the 3x3 kernels of the two DemosaicNet widths (output blocks
# are a compile-time size of the shared tiles), and the generic 1x1.
set(_alcedo_vulkan_nn_shader_dir "${ALCEDO_SRC_ROOT}/vulkan/nn/shader")
alcedo_add_slang_kernels(AlcedoVulkanKernels
    GROUP nn_conv_o6
    SOURCE "${_alcedo_vulkan_nn_shader_dir}/nn_conv_o6.slang"
    KERNELS nn_conv3x3_nhwc4_o6 nn_conv3x3_c6_nhwc4_o6 nn_post_output_nhwc4_o6
            nn_conv1x1_out3_nhwc4_i6 nn_conv1x1_residual_nhwc4_i6
)
alcedo_add_slang_kernels(AlcedoVulkanKernels
    GROUP nn_conv_o8
    SOURCE "${_alcedo_vulkan_nn_shader_dir}/nn_conv_o8.slang"
    KERNELS nn_conv3x3_nhwc4_o8 nn_conv3x3_c6_nhwc4_o8 nn_post_output_nhwc4_o8
            nn_conv1x1_out3_nhwc4_i8 nn_conv1x1_residual_nhwc4_i8
)
alcedo_add_slang_kernels(AlcedoVulkanKernels
    GROUP nn_conv1x1
    SOURCE "${_alcedo_vulkan_nn_shader_dir}/nn_conv1x1.slang"
    KERNELS nn_conv1x1_nhwc4
)

# Phase VK16: the structural kernels of the DemosaicNet product tile (the mono CFA pack, the
# residual unpack with the mosaic concat, and the tile assembly of demosaicnet_structural.cl).
alcedo_add_slang_kernels(AlcedoVulkanKernels
    GROUP demosaicnet
    SOURCE "${ALCEDO_SRC_ROOT}/decoders/processor/nn/vulkan_shader/demosaicnet.slang"
    KERNELS demosaicnet_pack_bayer_mono demosaicnet_pack_xtrans_mono demosaicnet_unpack_concat_mono
            demosaicnet_assemble_rgba demosaicnet_assemble_oriented
    INCLUDE_DIRS "${ALCEDO_SRC_ROOT}"
)

# Phase VK17: the histogram and the waveform of the final display image (the image kernels of the
# OpenCL scope program scope_analyzer.cl), the Overview, RGB Parade, and Vectorscope of the
# Inspect cards (#1379), and the color probe with its host copy (#1388).
alcedo_add_slang_kernels(AlcedoVulkanKernels
    GROUP scope
    SOURCE "${ALCEDO_SRC_ROOT}/edit/scope/vulkan_shader/scope.slang"
    KERNELS scope_accumulate_histogram scope_accumulate_waveform scope_overview
            scope_accumulate_parade scope_accumulate_vectorscope scope_probe scope_probe_image
)

set(_alcedo_vulkan_context_sources
    "${ALCEDO_SRC_ROOT}/vulkan/vulkan_api_counters.cpp"
    "${ALCEDO_SRC_ROOT}/vulkan/vulkan_compute_pipeline_cache.cpp"
    "${ALCEDO_SRC_ROOT}/vulkan/vulkan_context.cpp"
    "${ALCEDO_SRC_ROOT}/vulkan/vulkan_device_capabilities.cpp"
    "${ALCEDO_SRC_ROOT}/vulkan/vulkan_device_selection.cpp"
    "${ALCEDO_SRC_ROOT}/vulkan/vulkan_kernel_catalog.cpp"
    "${ALCEDO_SRC_ROOT}/vulkan/vulkan_kernel_inventory.cpp"
    "${ALCEDO_SRC_ROOT}/vulkan/vulkan_memory_allocator.cpp"
    "${ALCEDO_SRC_ROOT}/vulkan/vulkan_pipeline_cache_store.cpp"
    "${ALCEDO_SRC_ROOT}/vulkan/vulkan_requirements.cpp"
    "${ALCEDO_SRC_ROOT}/vulkan/vulkan_result.cpp"
    "${ALCEDO_SRC_ROOT}/vulkan/vulkan_shader_module_registry.cpp"
    "${ALCEDO_SRC_ROOT}/vulkan/vulkan_shared_frame_image.cpp"
    "${ALCEDO_SRC_ROOT}/vulkan/vulkan_test_fault.cpp"
)

# VulkanContext is a process singleton. It has one link form on each platform (#1413), the rule
# of AlcedoLog in utils/CMakeLists.txt: a DLL on Windows, static elsewhere. One DLL gives one copy
# whatever other first-party DLL links it. Other platforms build every first-party target static,
# so the executable holds the one copy.
if(WIN32)
    def_library(VulkanContext
        TYPE SHARED
        SOURCES ${_alcedo_vulkan_context_sources}
        PUBLIC_DEPS volk::volk_headers GPUOpen::VulkanMemoryAllocator ErrorRecord
        PRIVATE_DEPS volk::volk AlcedoLog Sha256Digest
    )
    set_target_properties(VulkanContext PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
    # CMake cannot extract an automatic .def from MSVC /GL objects: the export scan needs regular
    # COFF. A DLL is already an optimization boundary.
    target_compile_options(VulkanContext PRIVATE
        $<$<AND:$<COMPILE_LANGUAGE:CXX>,$<OR:$<CONFIG:Release>,$<CONFIG:RelWithDebInfo>,$<CONFIG:MinSizeRel>>>:/GL->
    )
    install(TARGETS VulkanContext RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
else()
    def_library(VulkanContext
        SOURCES ${_alcedo_vulkan_context_sources}
        PUBLIC_DEPS volk::volk_headers GPUOpen::VulkanMemoryAllocator ErrorRecord
        PRIVATE_DEPS volk::volk AlcedoLog Sha256Digest
    )
endif()
target_compile_definitions(VulkanContext PRIVATE
    ALCEDO_VULKAN_KERNEL_BUILD_ROOT="${ALCEDO_VULKAN_KERNEL_BUILD_ROOT}")

# The neural network layers of the Vulkan backend (#1036, phase VK15): tensor views, weight packing,
# the layer recording on VulkanBackend, the workspace, the activation slots, and the timestamp stage
# profiler. The Vulkan form of OpenClNn (src/image/CMakeLists.txt). Its kernel groups are above.
def_library(VulkanNn
    SOURCES
        "${ALCEDO_SRC_ROOT}/vulkan/nn/vulkan_nn_convolution.cpp"
        "${ALCEDO_SRC_ROOT}/vulkan/nn/vulkan_nn_stage_profiler.cpp"
        "${ALCEDO_SRC_ROOT}/vulkan/nn/vulkan_nn_workspace.cpp"
    PUBLIC_DEPS EditRuntimeVulkan VulkanContext
)

# The DemosaicNet modules of the Vulkan backend (#1036, phase VK16): the weight load and checks,
# the per-backend model cache and tile workspace, and the tile loop of the neural Develop. The
# Vulkan form of OpenClDemosaicNet (src/image/CMakeLists.txt). Its kernel group is demosaicnet.
def_library(VulkanDemosaicNet
    SOURCES "${ALCEDO_SRC_ROOT}/decoders/processor/nn/vulkan_demosaicnet.cpp"
    PUBLIC_DEPS VulkanNn NnSafetensors ${ALCEDO_OPENCV_CORE_DEPS}
)
target_compile_definitions(VulkanDemosaicNet PRIVATE
    ALCEDO_DEMOASICNET_MODEL_DIR="${ALCEDO_SRC_ROOT}/config/models")

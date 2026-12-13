# Metal target ownership (shader compilation infrastructure, GPU utilities, DemosaicNet).
if(ALCEDO_METAL_ENABLED)
    if(POLICY CMP0116)
        cmake_policy(SET CMP0116 NEW)
    endif()

    # Metallib/air outputs live under ALCEDO_BINARY_ROOT (src/ binary tree), not
    # CMAKE_CURRENT_BINARY_DIR (this domain's metal/ subdir). Paths must also be
    # CACHE INTERNAL so sibling domains (decoders, edit) can bake them into
    # compile definitions — ordinary set() is directory-local after Phase 3.
    set(METAL_UTILS_SRC "${ALCEDO_SRC_ROOT}/metal/metal_utils/metal_convert.metal")
    set(METAL_UTILS_AIR "${ALCEDO_BINARY_ROOT}/metal/metal_utils/metal_convert.air")
    set(METAL_UTILS_METALLIB "${ALCEDO_BINARY_ROOT}/metal/metal_utils/metal_convert.metallib"
        CACHE INTERNAL "Metal convert utils metallib path" FORCE)
    set(METAL_GEOMETRY_UTILS_SRC "${ALCEDO_SRC_ROOT}/metal/metal_utils/geometry_utils.metal")
    set(METAL_GEOMETRY_UTILS_AIR "${ALCEDO_BINARY_ROOT}/metal/metal_utils/geometry_utils.air")
    set(METAL_GEOMETRY_UTILS_METALLIB "${ALCEDO_BINARY_ROOT}/metal/metal_utils/geometry_utils.metallib"
        CACHE INTERNAL "Metal geometry utils metallib path" FORCE)
    set(METAL_LENS_CALIB_SRC "${ALCEDO_SRC_ROOT}/edit/runtime/lens/metal/shader/lens_calib.metal")
    set(METAL_LENS_CALIB_AIR "${ALCEDO_BINARY_ROOT}/edit/runtime/lens/metal/shader/lens_calib.air")
    set(METAL_LENS_CALIB_METALLIB "${ALCEDO_BINARY_ROOT}/edit/runtime/lens/metal/shader/lens_calib.metallib"
        CACHE INTERNAL "Metal lens calibration metallib path" FORCE)
    set(METAL_SCOPE_ANALYZER_SRC "${ALCEDO_SRC_ROOT}/edit/scope/metal_shader/scope_analyzer.metal")
    set(METAL_SCOPE_ANALYZER_AIR "${ALCEDO_BINARY_ROOT}/edit/scope/metal_shader/scope_analyzer.air")
    set(METAL_SCOPE_ANALYZER_METALLIB "${ALCEDO_BINARY_ROOT}/edit/scope/metal_shader/scope_analyzer.metallib"
        CACHE INTERNAL "Metal scope analyzer metallib path" FORCE)
    set(METAL_TO_LINEAR_REF_SRC "${ALCEDO_SRC_ROOT}/decoders/processor/operators/gpu/metal_shader/to_linear_ref.metal")
    set(METAL_TO_LINEAR_REF_AIR "${ALCEDO_BINARY_ROOT}/decoders/processor/operators/gpu/metal_shader/to_linear_ref.air")
    set(METAL_TO_LINEAR_REF_METALLIB "${ALCEDO_BINARY_ROOT}/decoders/processor/operators/gpu/metal_shader/to_linear_ref.metallib"
        CACHE INTERNAL "Metal ToLinearRef metallib path" FORCE)
    set(METAL_DEBAYER_RCD_SRC "${ALCEDO_SRC_ROOT}/decoders/processor/operators/gpu/metal_shader/debayer_rcd.metal")
    set(METAL_DEBAYER_RCD_AIR "${ALCEDO_BINARY_ROOT}/decoders/processor/operators/gpu/metal_shader/debayer_rcd.air")
    set(METAL_DEBAYER_RCD_METALLIB "${ALCEDO_BINARY_ROOT}/decoders/processor/operators/gpu/metal_shader/debayer_rcd.metallib"
        CACHE INTERNAL "Metal Debayer RCD metallib path" FORCE)
    set(METAL_CVT_REF_SPACE_SRC "${ALCEDO_SRC_ROOT}/decoders/processor/operators/gpu/metal_shader/cvt_ref_space.metal")
    set(METAL_CVT_REF_SPACE_AIR "${ALCEDO_BINARY_ROOT}/decoders/processor/operators/gpu/metal_shader/cvt_ref_space.air")
    set(METAL_CVT_REF_SPACE_METALLIB "${ALCEDO_BINARY_ROOT}/decoders/processor/operators/gpu/metal_shader/cvt_ref_space.metallib"
        CACHE INTERNAL "Metal ConvertToRefSpace metallib path" FORCE)
    # The highlight reconstruction by a local censored Gaussian estimate (#1275).
    set(METAL_HIGHLIGHT_RECONSTRUCT_SRC "${ALCEDO_SRC_ROOT}/decoders/processor/operators/gpu/metal_shader/highlight_censored_gaussian.metal")
    set(METAL_HIGHLIGHT_RECONSTRUCT_AIR "${ALCEDO_BINARY_ROOT}/decoders/processor/operators/gpu/metal_shader/highlight_censored_gaussian.air")
    set(METAL_HIGHLIGHT_RECONSTRUCT_METALLIB "${ALCEDO_BINARY_ROOT}/decoders/processor/operators/gpu/metal_shader/highlight_censored_gaussian.metallib"
        CACHE INTERNAL "Metal HighlightReconstruct metallib path" FORCE)
    set(METAL_XTRANS_INTERPOLATE_SRC "${ALCEDO_SRC_ROOT}/decoders/processor/operators/gpu/metal_shader/xtrans_interpolate.metal")
    set(METAL_XTRANS_INTERPOLATE_AIR "${ALCEDO_BINARY_ROOT}/decoders/processor/operators/gpu/metal_shader/xtrans_interpolate.air")
    set(METAL_XTRANS_INTERPOLATE_METALLIB "${ALCEDO_BINARY_ROOT}/decoders/processor/operators/gpu/metal_shader/xtrans_interpolate.metallib"
        CACHE INTERNAL "Metal X-Trans interpolate metallib path" FORCE)
    set(METAL_DEMOSAICNET_IO_SRC "${ALCEDO_SRC_ROOT}/decoders/processor/operators/gpu/metal_shader/demosaicnet_io.metal")
    set(METAL_DEMOSAICNET_IO_AIR "${ALCEDO_BINARY_ROOT}/decoders/processor/operators/gpu/metal_shader/demosaicnet_io.air")
    set(METAL_DEMOSAICNET_IO_METALLIB "${ALCEDO_BINARY_ROOT}/decoders/processor/operators/gpu/metal_shader/demosaicnet_io.metallib"
        CACHE INTERNAL "Metal DemosaicNet IO metallib path" FORCE)
    set(METAL_GEOMETRY_RESAMPLE_SRC "${ALCEDO_SRC_ROOT}/edit/runtime/metal/shader/geometry_resample.metal")
    set(METAL_GEOMETRY_RESAMPLE_AIR "${ALCEDO_BINARY_ROOT}/edit/runtime/metal/shader/geometry_resample.air")
    set(METAL_GEOMETRY_RESAMPLE_METALLIB "${ALCEDO_BINARY_ROOT}/edit/runtime/metal/shader/geometry_resample.metallib"
        CACHE INTERNAL "Metal DAG geometry resample metallib path" FORCE)
    set(METAL_CAMERA_COLOR_SRC "${ALCEDO_SRC_ROOT}/edit/runtime/metal/shader/camera_color.metal")
    set(METAL_CAMERA_COLOR_AIR "${ALCEDO_BINARY_ROOT}/edit/runtime/metal/shader/camera_color.air")
    set(METAL_CAMERA_COLOR_METALLIB "${ALCEDO_BINARY_ROOT}/edit/runtime/metal/shader/camera_color.metallib"
        CACHE INTERNAL "Metal DAG camera color metallib path" FORCE)
    set(METAL_PRIMARY_GRADE_SRC "${ALCEDO_SRC_ROOT}/edit/runtime/metal/shader/primary_grade.metal")
    set(METAL_PRIMARY_GRADE_AIR "${ALCEDO_BINARY_ROOT}/edit/runtime/metal/shader/primary_grade.air")
    set(METAL_PRIMARY_GRADE_METALLIB "${ALCEDO_BINARY_ROOT}/edit/runtime/metal/shader/primary_grade.metallib"
        CACHE INTERNAL "Metal DAG primary grade metallib path" FORCE)
    set(METAL_LOCAL_TONE_SRC "${ALCEDO_SRC_ROOT}/edit/runtime/metal/shader/local_tone.metal")
    set(METAL_LOCAL_TONE_AIR "${ALCEDO_BINARY_ROOT}/edit/runtime/metal/shader/local_tone.air")
    set(METAL_LOCAL_TONE_METALLIB "${ALCEDO_BINARY_ROOT}/edit/runtime/metal/shader/local_tone.metallib"
        CACHE INTERNAL "Metal DAG local tone metallib path" FORCE)
    set(METAL_MASK_SRC "${ALCEDO_SRC_ROOT}/edit/runtime/metal/shader/mask.metal")
    set(METAL_MASK_AIR "${ALCEDO_BINARY_ROOT}/edit/runtime/metal/shader/mask.air")
    set(METAL_MASK_METALLIB "${ALCEDO_BINARY_ROOT}/edit/runtime/metal/shader/mask.metallib"
        CACHE INTERNAL "Metal DAG mask metallib path" FORCE)
    set(METAL_DISPLAY_TO_AP1_SRC "${ALCEDO_SRC_ROOT}/edit/runtime/metal/shader/display_to_ap1.metal")
    set(METAL_DISPLAY_TO_AP1_AIR "${ALCEDO_BINARY_ROOT}/edit/runtime/metal/shader/display_to_ap1.air")
    set(METAL_DISPLAY_TO_AP1_METALLIB "${ALCEDO_BINARY_ROOT}/edit/runtime/metal/shader/display_to_ap1.metallib"
        CACHE INTERNAL "Metal DAG DisplayToAp1 metallib path" FORCE)
    set(METAL_DRT_SRC "${ALCEDO_SRC_ROOT}/edit/runtime/metal/shader/drt.metal")
    set(METAL_DRT_AIR "${ALCEDO_BINARY_ROOT}/edit/runtime/metal/shader/drt.air")
    set(METAL_DRT_METALLIB "${ALCEDO_BINARY_ROOT}/edit/runtime/metal/shader/drt.metallib"
        CACHE INTERNAL "Metal DAG DRT metallib path" FORCE)
    set(METAL_FILM_PRINT_SRC "${ALCEDO_SRC_ROOT}/edit/runtime/metal/shader/film_print.metal")
    set(METAL_FILM_PRINT_AIR "${ALCEDO_BINARY_ROOT}/edit/runtime/metal/shader/film_print.air")
    set(METAL_FILM_GRAIN_POST_SRC
        "${ALCEDO_SRC_ROOT}/edit/runtime/metal/shader/film_grain_post.metal")
    set(METAL_FILM_GRAIN_POST_AIR
        "${ALCEDO_BINARY_ROOT}/edit/runtime/metal/shader/film_grain_post.air")
    find_program(ALCEDO_XCRUN_EXECUTABLE xcrun REQUIRED)
    execute_process(
        COMMAND ${ALCEDO_XCRUN_EXECUTABLE} --sdk macosx --find metal
        RESULT_VARIABLE ALCEDO_METAL_COMPILER_STATUS
        OUTPUT_VARIABLE ALCEDO_METAL_EXECUTABLE
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_VARIABLE ALCEDO_METAL_COMPILER_ERROR
    )
    if(NOT ALCEDO_METAL_COMPILER_STATUS EQUAL 0)
        string(STRIP "${ALCEDO_METAL_COMPILER_ERROR}" ALCEDO_METAL_COMPILER_ERROR)
        message(FATAL_ERROR "Metal compiler is not available via xcrun. ${ALCEDO_METAL_COMPILER_ERROR}")
    endif()
    execute_process(
        COMMAND ${ALCEDO_XCRUN_EXECUTABLE} --sdk macosx --find metallib
        RESULT_VARIABLE ALCEDO_METALLIB_STATUS
        OUTPUT_VARIABLE ALCEDO_METALLIB_EXECUTABLE
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_VARIABLE ALCEDO_METALLIB_ERROR
    )
    if(NOT ALCEDO_METALLIB_STATUS EQUAL 0)
        string(STRIP "${ALCEDO_METALLIB_ERROR}" ALCEDO_METALLIB_ERROR)
        message(FATAL_ERROR "Metal library linker is not available via xcrun. ${ALCEDO_METALLIB_ERROR}")
    endif()

    set(ALCEDO_METAL_COMMON_COMPILE_FLAGS
        -MMD
        -fno-color-diagnostics
    )
    if(DEFINED CMAKE_OSX_DEPLOYMENT_TARGET AND NOT "${CMAKE_OSX_DEPLOYMENT_TARGET}" STREQUAL "")
        set(ALCEDO_METAL_SHADER_DEPLOYMENT_TARGET_DEFAULT "${CMAKE_OSX_DEPLOYMENT_TARGET}")
    else()
        set(ALCEDO_METAL_SHADER_DEPLOYMENT_TARGET_DEFAULT "13.3")
    endif()
    if(NOT DEFINED ALCEDO_METAL_SHADER_DEPLOYMENT_TARGET OR
       "${ALCEDO_METAL_SHADER_DEPLOYMENT_TARGET}" STREQUAL "" OR
       "${ALCEDO_METAL_SHADER_DEPLOYMENT_TARGET}" STREQUAL "13.0")
        set(ALCEDO_METAL_SHADER_DEPLOYMENT_TARGET
            "${ALCEDO_METAL_SHADER_DEPLOYMENT_TARGET_DEFAULT}"
            CACHE STRING
            "macOS deployment target used when compiling Metal shaders."
            FORCE
        )
    else()
        set(ALCEDO_METAL_SHADER_DEPLOYMENT_TARGET
            "${ALCEDO_METAL_SHADER_DEPLOYMENT_TARGET}"
            CACHE STRING
            "macOS deployment target used when compiling Metal shaders."
        )
    endif()
    set(ALCEDO_METAL_PLATFORM_COMPILE_FLAGS)
    if(NOT "${ALCEDO_METAL_SHADER_DEPLOYMENT_TARGET}" STREQUAL "")
        list(APPEND ALCEDO_METAL_PLATFORM_COMPILE_FLAGS
            "-mmacosx-version-min=${ALCEDO_METAL_SHADER_DEPLOYMENT_TARGET}"
        )
    endif()
    set(ALCEDO_METAL_MODULE_CACHE_DIR "${ALCEDO_BINARY_ROOT}/metal/module-cache")
    set(ALCEDO_METAL_CONFIG_COMPILE_FLAGS
        $<$<CONFIG:Debug>:-gline-tables-only>
        $<$<CONFIG:RelWithDebInfo>:-O2>
        $<$<CONFIG:RelWithDebInfo>:-gline-tables-only>
        $<$<OR:$<CONFIG:Release>,$<CONFIG:MinSizeRel>>:-O3>
    )

    function(alcedo_add_metal_library shader_target source_file air_file metallib_file compile_comment
             link_comment)
        set(options)
        set(oneValueArgs)
        set(multiValueArgs DEPENDS COMPILE_FLAGS LINK_AIR)
        cmake_parse_arguments(ARG "${options}" "${oneValueArgs}" "${multiValueArgs}" ${ARGN})

        get_filename_component(_air_dir "${air_file}" DIRECTORY)
        set(_depfile "${air_file}.d")

        add_custom_command(
            OUTPUT "${air_file}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${_air_dir}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${ALCEDO_METAL_MODULE_CACHE_DIR}"
            COMMAND ${ALCEDO_METAL_EXECUTABLE}
                    ${ALCEDO_METAL_COMMON_COMPILE_FLAGS}
                    ${ALCEDO_METAL_PLATFORM_COMPILE_FLAGS}
                    ${ALCEDO_METAL_CONFIG_COMPILE_FLAGS}
                    ${ARG_COMPILE_FLAGS}
                    -fmodules-cache-path="${ALCEDO_METAL_MODULE_CACHE_DIR}"
                    -MF "${_depfile}"
                    -c "${source_file}"
                    -o "${air_file}"
            DEPENDS "${source_file}" ${ARG_DEPENDS}
            DEPFILE "${_depfile}"
            BYPRODUCTS "${_depfile}"
            COMMENT "${compile_comment}"
            VERBATIM
            COMMAND_EXPAND_LISTS
        )
        add_custom_command(
            OUTPUT "${metallib_file}"
            COMMAND ${ALCEDO_METALLIB_EXECUTABLE} "${air_file}" ${ARG_LINK_AIR} -o "${metallib_file}"
            DEPENDS "${air_file}" ${ARG_LINK_AIR}
            COMMENT "${link_comment}"
            VERBATIM
        )
        add_custom_target(${shader_target} DEPENDS "${metallib_file}")

        # Every metallib this function builds ships in the bundle. Registering here keeps the
        # runtime list from missing a library that a pass loads.
        set_property(GLOBAL APPEND PROPERTY ALCEDO_METAL_RUNTIME_LIB_FILES "${metallib_file}")
        set_property(GLOBAL APPEND PROPERTY ALCEDO_METAL_SHADER_TARGETS "${shader_target}")
    endfunction()
    set_property(GLOBAL PROPERTY ALCEDO_METAL_RUNTIME_LIB_FILES "")
    set_property(GLOBAL PROPERTY ALCEDO_METAL_SHADER_TARGETS "")

    alcedo_add_metal_library(
        MetalUtilsShaders
        "${METAL_UTILS_SRC}"
        "${METAL_UTILS_AIR}"
        "${METAL_UTILS_METALLIB}"
        "Compiling Metal utility shaders"
        "Linking Metal utility library"
    )

    alcedo_add_metal_library(
        MetalGeometryUtilsShaders
        "${METAL_GEOMETRY_UTILS_SRC}"
        "${METAL_GEOMETRY_UTILS_AIR}"
        "${METAL_GEOMETRY_UTILS_METALLIB}"
        "Compiling Metal geometry utility shaders"
        "Linking Metal geometry utility library"
    )

    alcedo_add_metal_library(
        LensCalibrationMetalShaders
        "${METAL_LENS_CALIB_SRC}"
        "${METAL_LENS_CALIB_AIR}"
        "${METAL_LENS_CALIB_METALLIB}"
        "Compiling Metal lens calibration shader"
        "Linking Metal lens calibration library"
    )

    alcedo_add_metal_library(
        ScopeAnalyzerMetalShaders
        "${METAL_SCOPE_ANALYZER_SRC}"
        "${METAL_SCOPE_ANALYZER_AIR}"
        "${METAL_SCOPE_ANALYZER_METALLIB}"
        "Compiling Metal scope analyzer shader"
        "Linking Metal scope analyzer library"
    )

    alcedo_add_metal_library(
        MetalToLinearRefShaders
        "${METAL_TO_LINEAR_REF_SRC}"
        "${METAL_TO_LINEAR_REF_AIR}"
        "${METAL_TO_LINEAR_REF_METALLIB}"
        "Compiling Metal ToLinearRef shader"
        "Linking Metal ToLinearRef library"
    )

    alcedo_add_metal_library(
        MetalDebayerRcdShaders
        "${METAL_DEBAYER_RCD_SRC}"
        "${METAL_DEBAYER_RCD_AIR}"
        "${METAL_DEBAYER_RCD_METALLIB}"
        "Compiling Metal Debayer RCD shader"
        "Linking Metal Debayer RCD library"
    )

    alcedo_add_metal_library(
        MetalHighlightReconstructShaders
        "${METAL_HIGHLIGHT_RECONSTRUCT_SRC}"
        "${METAL_HIGHLIGHT_RECONSTRUCT_AIR}"
        "${METAL_HIGHLIGHT_RECONSTRUCT_METALLIB}"
        "Compiling Metal HighlightReconstruct shader"
        "Linking Metal HighlightReconstruct library"
    )

    alcedo_add_metal_library(
        MetalXTransInterpolateShaders

        "${METAL_XTRANS_INTERPOLATE_SRC}"
        "${METAL_XTRANS_INTERPOLATE_AIR}"
        "${METAL_XTRANS_INTERPOLATE_METALLIB}"
        "Compiling Metal X-Trans interpolate shader"
        "Linking Metal X-Trans interpolate library"
    )

    alcedo_add_metal_library(
        MetalCvtRefSpaceShaders
        "${METAL_CVT_REF_SPACE_SRC}"
        "${METAL_CVT_REF_SPACE_AIR}"
        "${METAL_CVT_REF_SPACE_METALLIB}"
        "Compiling Metal ConvertToRefSpace shader"
        "Linking Metal ConvertToRefSpace library"
    )

    alcedo_add_metal_library(
        MetalDemosaicNetIoShaders
        "${METAL_DEMOSAICNET_IO_SRC}"
        "${METAL_DEMOSAICNET_IO_AIR}"
        "${METAL_DEMOSAICNET_IO_METALLIB}"
        "Compiling Metal DemosaicNet IO shader"
        "Linking Metal DemosaicNet IO library"
    )

    alcedo_add_metal_library(
        GpuDagGeometryResampleShaders
        "${METAL_GEOMETRY_RESAMPLE_SRC}"
        "${METAL_GEOMETRY_RESAMPLE_AIR}"
        "${METAL_GEOMETRY_RESAMPLE_METALLIB}"
        "Compiling Metal DAG geometry resample shader"
        "Linking Metal DAG geometry resample library"
    )

    alcedo_add_metal_library(
        GpuDagCameraColorShaders
        "${METAL_CAMERA_COLOR_SRC}"
        "${METAL_CAMERA_COLOR_AIR}"
        "${METAL_CAMERA_COLOR_METALLIB}"
        "Compiling Metal DAG camera color shader"
        "Linking Metal DAG camera color library"
        DEPENDS "${ALCEDO_INCLUDE_ROOT}/color/color_encoding_math.h"
                "${ALCEDO_INCLUDE_ROOT}/edit/runtime/dng_profile_gpu_math.h"
                "${ALCEDO_INCLUDE_ROOT}/edit/runtime/aces_reference_gamut_compression.h"
    )

    alcedo_add_metal_library(
        GpuDagPrimaryGradeShaders
        "${METAL_PRIMARY_GRADE_SRC}"
        "${METAL_PRIMARY_GRADE_AIR}"
        "${METAL_PRIMARY_GRADE_METALLIB}"
        "Compiling Metal DAG primary grade shader"
        "Linking Metal DAG primary grade library"
        DEPENDS "${ALCEDO_INCLUDE_ROOT}/color/color_encoding_math.h"
                "${ALCEDO_SRC_ROOT}/edit/runtime/metal/shader/oklab_math.h"
    )

    alcedo_add_metal_library(
        GpuDagLocalToneShaders
        "${METAL_LOCAL_TONE_SRC}"
        "${METAL_LOCAL_TONE_AIR}"
        "${METAL_LOCAL_TONE_METALLIB}"
        "Compiling Metal DAG local tone shader"
        "Linking Metal DAG local tone library"
        DEPENDS "${ALCEDO_INCLUDE_ROOT}/color/color_encoding_math.h"
    )

    alcedo_add_metal_library(
        GpuDagMaskShaders
        "${METAL_MASK_SRC}"
        "${METAL_MASK_AIR}"
        "${METAL_MASK_METALLIB}"
        "Compiling Metal DAG mask shader"
        "Linking Metal DAG mask library"
        DEPENDS "${ALCEDO_INCLUDE_ROOT}/color/color_encoding_math.h"
                "${ALCEDO_SRC_ROOT}/edit/runtime/metal/shader/oklab_math.h"
    )

    # The film print has its own AIR file with no fast math, as its CUDA and OpenCL programs have.
    # The DRT metallib links it, so the DRT passes read one library.
    get_filename_component(_film_print_air_dir "${METAL_FILM_PRINT_AIR}" DIRECTORY)
    add_custom_command(
        OUTPUT "${METAL_FILM_PRINT_AIR}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${_film_print_air_dir}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${ALCEDO_METAL_MODULE_CACHE_DIR}"
        COMMAND ${ALCEDO_METAL_EXECUTABLE}
                ${ALCEDO_METAL_COMMON_COMPILE_FLAGS}
                ${ALCEDO_METAL_PLATFORM_COMPILE_FLAGS}
                ${ALCEDO_METAL_CONFIG_COMPILE_FLAGS}
                -ffast-math
                -fmodules-cache-path="${ALCEDO_METAL_MODULE_CACHE_DIR}"
                -MF "${METAL_FILM_PRINT_AIR}.d"
                -c "${METAL_FILM_PRINT_SRC}"
                -o "${METAL_FILM_PRINT_AIR}"
        DEPENDS "${METAL_FILM_PRINT_SRC}"
                "${ALCEDO_INCLUDE_ROOT}/edit/runtime/film/film_print_math.h"
                "${ALCEDO_INCLUDE_ROOT}/edit/runtime/film/film_grain_field.h"
                "${ALCEDO_INCLUDE_ROOT}/edit/runtime/film/film_grain_tile.h"
                "${ALCEDO_INCLUDE_ROOT}/edit/runtime/film/film_grain_negative.h"
                "${ALCEDO_INCLUDE_ROOT}/edit/runtime/aces_reference_gamut_compression.h"
                "${ALCEDO_INCLUDE_ROOT}/color/color_encoding_math.h"
        DEPFILE "${METAL_FILM_PRINT_AIR}.d"
        BYPRODUCTS "${METAL_FILM_PRINT_AIR}.d"
        COMMENT "Compiling Metal DAG film print shader"
        VERBATIM
        COMMAND_EXPAND_LISTS
    )

    # The DRT/Post Film Grain has its own AIR file for the power exp2(y log2 x) of
    # CE_METAL_POW_EXP2_LOG2 (color_encoding_math.h); the other DRT shaders keep precise::pow. The
    # DRT metallib links it.
    get_filename_component(_film_grain_post_air_dir "${METAL_FILM_GRAIN_POST_AIR}" DIRECTORY)
    add_custom_command(
        OUTPUT "${METAL_FILM_GRAIN_POST_AIR}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${_film_grain_post_air_dir}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${ALCEDO_METAL_MODULE_CACHE_DIR}"
        COMMAND ${ALCEDO_METAL_EXECUTABLE}
                ${ALCEDO_METAL_COMMON_COMPILE_FLAGS}
                ${ALCEDO_METAL_PLATFORM_COMPILE_FLAGS}
                ${ALCEDO_METAL_CONFIG_COMPILE_FLAGS}
                -DCE_METAL_POW_EXP2_LOG2
                -fmodules-cache-path="${ALCEDO_METAL_MODULE_CACHE_DIR}"
                -MF "${METAL_FILM_GRAIN_POST_AIR}.d"
                -c "${METAL_FILM_GRAIN_POST_SRC}"
                -o "${METAL_FILM_GRAIN_POST_AIR}"
        DEPENDS "${METAL_FILM_GRAIN_POST_SRC}"
                "${ALCEDO_INCLUDE_ROOT}/edit/runtime/film/film_grain_field.h"
                "${ALCEDO_INCLUDE_ROOT}/edit/runtime/film/film_grain_tile.h"
                "${ALCEDO_INCLUDE_ROOT}/edit/runtime/film/film_grain_post.h"
                "${ALCEDO_INCLUDE_ROOT}/color/color_encoding_math.h"
        DEPFILE "${METAL_FILM_GRAIN_POST_AIR}.d"
        BYPRODUCTS "${METAL_FILM_GRAIN_POST_AIR}.d"
        COMMENT "Compiling Metal DAG DRT/Post Film Grain shader"
        VERBATIM
        COMMAND_EXPAND_LISTS
    )

    alcedo_add_metal_library(
        GpuDagDrtShaders
        "${METAL_DRT_SRC}"
        "${METAL_DRT_AIR}"
        "${METAL_DRT_METALLIB}"
        "Compiling Metal DAG DRT shader"
        "Linking Metal DAG DRT library"
        DEPENDS
            "${ALCEDO_SRC_ROOT}/edit/runtime/metal/shader/drt_aces.metal"
            "${ALCEDO_SRC_ROOT}/edit/runtime/metal/shader/drt_opendrt.metal"
            "${ALCEDO_SRC_ROOT}/edit/runtime/metal/shader/drt_neighbor.metal"
            "${ALCEDO_SRC_ROOT}/edit/runtime/metal/shader/film_print_scan.metal"
            "${ALCEDO_INCLUDE_ROOT}/edit/runtime/film/film_print_math.h"
            "${ALCEDO_INCLUDE_ROOT}/edit/runtime/film/film_grain_field.h"
            "${ALCEDO_INCLUDE_ROOT}/edit/runtime/film/film_grain_tile.h"
            "${ALCEDO_INCLUDE_ROOT}/edit/runtime/film/film_grain_negative.h"
            "${ALCEDO_INCLUDE_ROOT}/edit/runtime/aces_reference_gamut_compression.h"
            "${ALCEDO_INCLUDE_ROOT}/color/color_encoding_math.h"
        LINK_AIR "${METAL_FILM_PRINT_AIR}" "${METAL_FILM_GRAIN_POST_AIR}"
    )

    # The ACES 2.0 inverse is checked against OpenColorIO within 1e-3; fast math is off.
    alcedo_add_metal_library(
        GpuDagDisplayToAp1Shaders
        "${METAL_DISPLAY_TO_AP1_SRC}"
        "${METAL_DISPLAY_TO_AP1_AIR}"
        "${METAL_DISPLAY_TO_AP1_METALLIB}"
        "Compiling Metal DAG DisplayToAp1 shader"
        "Linking Metal DAG DisplayToAp1 library"
        DEPENDS "${ALCEDO_INCLUDE_ROOT}/color/color_encoding_math.h"
                "${ALCEDO_INCLUDE_ROOT}/edit/runtime/aces2_reference_math.h"
                "${ALCEDO_INCLUDE_ROOT}/edit/runtime/display_to_ap1_math.h"
                "${ALCEDO_INCLUDE_ROOT}/edit/runtime/raster_linearize_math.h"
        COMPILE_FLAGS -fno-fast-math
    )

    add_custom_target(GpuDagMetalShaders DEPENDS
        "${METAL_DISPLAY_TO_AP1_METALLIB}"
        "${METAL_GEOMETRY_RESAMPLE_METALLIB}"
        "${METAL_CAMERA_COLOR_METALLIB}"
        "${METAL_PRIMARY_GRADE_METALLIB}"
        "${METAL_LOCAL_TONE_METALLIB}"
        "${METAL_MASK_METALLIB}"
        "${METAL_DRT_METALLIB}"
    )

    add_custom_target(RawProcessorOpMetalShaders DEPENDS
        "${METAL_TO_LINEAR_REF_METALLIB}"
        "${METAL_DEBAYER_RCD_METALLIB}"
        "${METAL_HIGHLIGHT_RECONSTRUCT_METALLIB}"
        "${METAL_XTRANS_INTERPOLATE_METALLIB}"
        "${METAL_CVT_REF_SPACE_METALLIB}"
        "${METAL_DEMOSAICNET_IO_METALLIB}"
    )
    get_property(ALCEDO_METAL_RUNTIME_LIBS GLOBAL PROPERTY ALCEDO_METAL_RUNTIME_LIB_FILES)
    set(ALCEDO_METAL_RUNTIME_LIBS "${ALCEDO_METAL_RUNTIME_LIBS}" CACHE INTERNAL
        "Metal shader libraries required at runtime." FORCE
    )
    get_property(ALCEDO_METAL_SHADER_TARGETS GLOBAL PROPERTY ALCEDO_METAL_SHADER_TARGETS)
    set(ALCEDO_METAL_SHADER_TARGETS "${ALCEDO_METAL_SHADER_TARGETS}" CACHE INTERNAL
        "Targets that build the Metal runtime libraries." FORCE
    )

    # Source paths are relative to ALCEDO_SRC_ROOT (this file lives under metal/).
    def_library(MetalContext SOURCES "${ALCEDO_SRC_ROOT}/metal/metal_context.cpp")
    target_link_libraries(MetalContext PUBLIC alcedo::metal_cpp)
    def_library(MetalImage SOURCES "${ALCEDO_SRC_ROOT}/image/metal_image.cpp" PUBLIC_DEPS MetalContext alcedo::metal_cpp ${ALCEDO_OPENCV_CORE_DEPS})
    def_library(MetalUtils
        SOURCES "${ALCEDO_SRC_ROOT}/metal/metal_utils/metal_convert_utils.cpp"
        PUBLIC_DEPS MetalContext MetalImage alcedo::metal_cpp ${ALCEDO_OPENCV_CORE_DEPS}
    )
    add_dependencies(MetalUtils MetalUtilsShaders)
    target_compile_definitions(MetalUtils PRIVATE ALCEDO_METAL_UTILS_METALLIB_PATH="${METAL_UTILS_METALLIB}")
    def_library(MetalGeometryUtils
        SOURCES "${ALCEDO_SRC_ROOT}/metal/metal_utils/geometry_utils.cpp"
        PUBLIC_DEPS MetalImage alcedo::metal_cpp ${ALCEDO_OPENCV_CORE_DEPS} libraw::raw_r
    )
    add_dependencies(MetalGeometryUtils MetalGeometryUtilsShaders)
    target_compile_definitions(MetalGeometryUtils PRIVATE ALCEDO_METAL_GEOMETRY_UTILS_METALLIB_PATH="${METAL_GEOMETRY_UTILS_METALLIB}")

    # Fixed Metal MPSGraph DemosaicNet modules and lazy model cache.
    def_library(MetalDemosaicNet
        SOURCES
            "${ALCEDO_SRC_ROOT}/decoders/processor/nn/metal_demosaicnet_module.mm"
            "${ALCEDO_SRC_ROOT}/decoders/processor/nn/metal_demosaicnet_cache.mm"
        PUBLIC_DEPS
            MetalContext
            NnSafetensors
            alcedo::metal_cpp
    )
    target_compile_definitions(MetalDemosaicNet PUBLIC HAVE_METAL)
    target_compile_definitions(MetalDemosaicNet PRIVATE
        ALCEDO_DEMOASICNET_MODEL_DIR="${ALCEDO_SRC_ROOT}/config/models"
        ALCEDO_METAL_DEMOSAICNET_IO_METALLIB_PATH="${METAL_DEMOSAICNET_IO_METALLIB}"
    )
    target_compile_options(MetalDemosaicNet PRIVATE
        $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>
    )
    set_source_files_properties(
        "${ALCEDO_SRC_ROOT}/decoders/processor/nn/metal_demosaicnet_module.mm"
        "${ALCEDO_SRC_ROOT}/decoders/processor/nn/metal_demosaicnet_cache.mm"
        PROPERTIES
            COMPILE_FLAGS "-fobjc-arc"
            LANGUAGE OBJCXX
    )
    add_dependencies(MetalDemosaicNet MetalDemosaicNetIoShaders)
    target_link_libraries(MetalDemosaicNet PUBLIC
        "-framework Foundation"
        "-framework Metal"
        "-framework MetalPerformanceShaders"
        "-framework MetalPerformanceShadersGraph"
    )

    # Tile IO orchestration for the Metal Neural Engine develop path.
    def_library(MetalDemosaicNetEntry
        SOURCES
            "${ALCEDO_SRC_ROOT}/decoders/processor/nn/metal_demosaicnet_tiled.mm"
        PUBLIC_DEPS
            MetalDemosaicNet
            MetalImage
            MetalContext
            alcedo::metal_cpp
            ${ALCEDO_OPENCV_CORE_DEPS}
            libraw::raw_r
    )
    target_compile_definitions(MetalDemosaicNetEntry PUBLIC HAVE_METAL)
    target_compile_definitions(MetalDemosaicNetEntry PRIVATE
        ALCEDO_METAL_DEMOSAICNET_IO_METALLIB_PATH="${METAL_DEMOSAICNET_IO_METALLIB}"
        ALCEDO_DEMOASICNET_MODEL_DIR="${ALCEDO_SRC_ROOT}/config/models"
    )
    target_compile_options(MetalDemosaicNetEntry PRIVATE
        $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>
    )
    set_source_files_properties(
        "${ALCEDO_SRC_ROOT}/decoders/processor/nn/metal_demosaicnet_tiled.mm"
        PROPERTIES
            COMPILE_FLAGS "-fobjc-arc"
            LANGUAGE OBJCXX
    )
    add_dependencies(MetalDemosaicNetEntry MetalDemosaicNetIoShaders)
    target_link_libraries(MetalDemosaicNetEntry PUBLIC
        "-framework Foundation"
        "-framework Metal"
        "-framework MetalPerformanceShaders"
        "-framework MetalPerformanceShadersGraph"
    )
endif()

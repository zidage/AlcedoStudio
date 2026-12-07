cmake_minimum_required(VERSION 3.21)

if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin" AND
   (NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET OR "${CMAKE_OSX_DEPLOYMENT_TARGET}" STREQUAL ""))
    set(CMAKE_OSX_DEPLOYMENT_TARGET "13.3" CACHE STRING "Minimum macOS version supported by the built binaries." FORCE)
endif()

#set(CMAKE_C_COMPILER "clang")
#set(CMAKE_CXX_COMPILER "clang++")
# Compiler flags.

project(alcedo VERSION 0.3.8 LANGUAGES C CXX)

# Update metadata is compiled into the application. Release builds must set a
# real Ed25519 public key. An empty key disables network update checks instead
# of accepting an unsigned feed.
math(EXPR _alcedo_default_build_number
    "${PROJECT_VERSION_MAJOR} * 1000000 + ${PROJECT_VERSION_MINOR} * 1000 + ${PROJECT_VERSION_PATCH}")
set(ALCEDO_BUILD_NUMBER "${_alcedo_default_build_number}"
    CACHE STRING "Monotonic application build number used by updates and macOS CFBundleVersion.")
# Update channels keep test and official builds on separate feeds. A beta
# build checks the beta manifest; an official build checks stable. The channel
# also namespaces the per-channel trusted sequence so one feed cannot roll back
# the other. Override ALCEDO_UPDATE_BASE_URL for local staging; the manifest URL
# itself always follows the channel.
set(ALCEDO_UPDATE_CHANNEL "stable"
    CACHE STRING "Update channel the build checks: 'stable' (official) or 'beta' (test).")
set_property(CACHE ALCEDO_UPDATE_CHANNEL PROPERTY STRINGS stable beta)
if(NOT ALCEDO_UPDATE_CHANNEL STREQUAL "stable" AND NOT ALCEDO_UPDATE_CHANNEL STREQUAL "beta")
    message(FATAL_ERROR "ALCEDO_UPDATE_CHANNEL must be 'stable' or 'beta', got: '${ALCEDO_UPDATE_CHANNEL}'")
endif()
set(ALCEDO_UPDATE_BASE_URL "https://static.aoraw.org/updates"
    CACHE STRING "Base URL hosting the per-channel signed update manifests.")
if(WIN32)
    set(_alcedo_update_platform "windows-x86_64")
elseif(APPLE AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm64|aarch64)$")
    set(_alcedo_update_platform "macos-arm64")
elseif(APPLE)
    set(_alcedo_update_platform "macos-x86_64")
else()
    set(_alcedo_update_platform "unsupported")
endif()
set(ALCEDO_UPDATE_MANIFEST_URL
    "${ALCEDO_UPDATE_BASE_URL}/v1/${ALCEDO_UPDATE_CHANNEL}/${_alcedo_update_platform}/manifest.json")
# Signed LUT package feed (docs/lut-package-system.md). It is signed with the
# update key and has no expiry. The application ships no LUTs, so Settings
# downloads the official packages from this feed. Empty disables LUT package
# checks and downloads in this build. A build directory configured before this
# default existed keeps its cached value; pass -DALCEDO_LUT_PACKAGE_FEED_URL=...
set(ALCEDO_LUT_PACKAGE_FEED_URL "https://static.aoraw.org/luts/v1/manifest.json"
    CACHE STRING "HTTPS URL of the signed LUT package manifest. Empty disables LUT packages.")
if(NOT "${ALCEDO_LUT_PACKAGE_FEED_URL}" STREQUAL "" AND
   NOT "${ALCEDO_LUT_PACKAGE_FEED_URL}" MATCHES "^https://[^/@]+/.+")
    message(FATAL_ERROR "ALCEDO_LUT_PACKAGE_FEED_URL must be an HTTPS URL without user info.")
endif()
# Signed AI model package feed (docs/roadmap/alcedo_studio/ai/external_ai_model_download_plan.md,
# P2). It is signed with the update key and has no expiry. Settings downloads the AI Mask model
# set from it. Empty disables AI model package checks and downloads in this build.
set(ALCEDO_AI_MODEL_FEED_URL "https://static.aoraw.org/ai-models/v1/manifest.json"
    CACHE STRING "HTTPS URL of the signed AI model package manifest. Empty disables AI model packages.")
if(NOT "${ALCEDO_AI_MODEL_FEED_URL}" STREQUAL "" AND
   NOT "${ALCEDO_AI_MODEL_FEED_URL}" MATCHES "^https://[^/@]+/.+")
    message(FATAL_ERROR "ALCEDO_AI_MODEL_FEED_URL must be an HTTPS URL without user info.")
endif()
set(ALCEDO_UPDATE_PUBLIC_KEY_FILE
    "${CMAKE_SOURCE_DIR}/alcedo_studio/src/config/update_public_key.txt"
    CACHE FILEPATH "File containing the canonical Base64 Ed25519 update public key.")
set(ALCEDO_UPDATE_PUBLIC_KEY_BASE64 ""
    CACHE STRING "Base64-encoded 32-byte Ed25519 update public key. Empty disables updates.")
if(EXISTS "${ALCEDO_UPDATE_PUBLIC_KEY_FILE}")
    file(READ "${ALCEDO_UPDATE_PUBLIC_KEY_FILE}" _alcedo_update_public_key_from_file LIMIT 4096)
    string(STRIP "${_alcedo_update_public_key_from_file}" _alcedo_update_public_key_from_file)
    if(NOT "${_alcedo_update_public_key_from_file}" STREQUAL "")
        # The tracked public-key file is the canonical trust root. Keep VS Code,
        # command-line, and CI release configurations on the same key.
        set(ALCEDO_UPDATE_PUBLIC_KEY_BASE64 "${_alcedo_update_public_key_from_file}"
            CACHE STRING "Base64-encoded 32-byte Ed25519 update public key. Empty disables updates."
            FORCE)
    endif()
endif()
if(NOT "${ALCEDO_UPDATE_PUBLIC_KEY_BASE64}" STREQUAL "")
    string(LENGTH "${ALCEDO_UPDATE_PUBLIC_KEY_BASE64}" _alcedo_update_public_key_length)
    if(NOT _alcedo_update_public_key_length EQUAL 44 OR
       NOT "${ALCEDO_UPDATE_PUBLIC_KEY_BASE64}" MATCHES "^[A-Za-z0-9+/]+=$")
        message(FATAL_ERROR
            "The update public key must be the standard Base64 encoding of a 32-byte Ed25519 key.")
    endif()
endif()
option(ALCEDO_REQUIRE_UPDATE_KEY
       "Fail configuration when the update public key is empty. Release presets enable this."
       OFF)
if(ALCEDO_REQUIRE_UPDATE_KEY AND "${ALCEDO_UPDATE_PUBLIC_KEY_BASE64}" STREQUAL "")
    message(FATAL_ERROR
        "ALCEDO_UPDATE_PUBLIC_KEY_BASE64 is required by this release preset. "
        "Generate the offline update key first; see docs/update-system.md.")
endif()
# Packaged installers may download and install updates. Build-tree Release
# binaries may only check the production feed (UI validation).
option(ALCEDO_UPDATE_ALLOW_INSTALL
       "Allow download and install of signed updates. Enable only when packaging."
       OFF)
unset(_alcedo_update_public_key_from_file)
unset(_alcedo_update_public_key_length)

set(BUILD_SHARED_LIBS OFF CACHE BOOL "Build alcedo libraries as static by default." FORCE)

if(APPLE)
    enable_language(OBJCXX)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
# set(BUILD_STATIC_LIBS ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(APPLE)
    set(ALCEDO_ENABLE_CUDA_DEFAULT OFF)
    set(ALCEDO_ENABLE_METAL_DEFAULT ON)
    set(ALCEDO_ENABLE_OPENCL_DEFAULT OFF)
else()
    set(ALCEDO_ENABLE_CUDA_DEFAULT ON)
    set(ALCEDO_ENABLE_METAL_DEFAULT OFF)
    set(ALCEDO_ENABLE_OPENCL_DEFAULT ON)
endif()

option(ALCEDO_ENABLE_CUDA "Enable CUDA-accelerated pipeline backends when CUDA is available." ${ALCEDO_ENABLE_CUDA_DEFAULT})
option(ALCEDO_ENABLE_METAL "Enable Metal-accelerated pipeline backends when building on Apple platforms." ${ALCEDO_ENABLE_METAL_DEFAULT})
option(ALCEDO_ENABLE_OPENCL "Enable OpenCL support when the OpenCL SDK/ICD loader is available." ${ALCEDO_ENABLE_OPENCL_DEFAULT})
option(ALCEDO_ENABLE_BRUSH_MASK
       "Compile the detached Brush mask module (model, overlay geometry, sampling); not part of the shipped product."
       OFF)
option(ALCEDO_BUILD_CUDA_DLLS
       "Build first-party CUDA implementation targets as DLLs to reduce incremental link time."
       ${WIN32})
option(ALCEDO_BUILD_TESTS "Build alcedo tests and demos." ON)
# Sanitizer of the first-party code (#809): "address" (MSVC or Clang AddressSanitizer) or
# "thread" (Clang ThreadSanitizer). Third-party code built in the tree is not instrumented.
# A sanitizer build has its own build directory (presets win_debug_asan, macos_debug_tsan).
set(ALCEDO_SANITIZER ""
    CACHE STRING
    "Instrument first-party code with a sanitizer: empty (none), address, or thread.")
set_property(CACHE ALCEDO_SANITIZER PROPERTY STRINGS "" address thread)
if(NOT ALCEDO_SANITIZER STREQUAL "" AND
   NOT ALCEDO_SANITIZER STREQUAL "address" AND
   NOT ALCEDO_SANITIZER STREQUAL "thread")
    message(FATAL_ERROR "ALCEDO_SANITIZER must be empty, address, or thread: '${ALCEDO_SANITIZER}'")
endif()
if(ALCEDO_SANITIZER STREQUAL "thread" AND MSVC)
    message(FATAL_ERROR "ALCEDO_SANITIZER=thread needs Clang; MSVC has no ThreadSanitizer.")
endif()
option(ALCEDO_MACOS_BUNDLE
       "Build alcedo_main as a macOS .app bundle (intended for packaging/install)."
       OFF)
option(ALCEDO_MACDEPLOYQT_STRIP
       "Allow macdeployqt to strip binaries during macOS app deployment."
       OFF)
option(ALCEDO_MACOS_VERIFY_BUNDLE_DEPS
       "Fail macOS packaging when the app bundle contains dependencies that require the build machine."
       ON)
option(ALCEDO_GENERATE_QMLTYPES
       "Generate QML type metadata for the alcedo_main QML module."
       ON)
set(ALCEDO_MACOS_CODESIGN_IDENTITY "-"
    CACHE STRING
    "Code-sign identity for macOS bundle after deployment (use '-' for ad-hoc signing, empty to skip).")
set(ALCEDO_MACOS_CODESIGN_OPTIONS ""
    CACHE STRING
    "Semicolon-separated extra options passed to codesign for macOS bundle signing. Use '--options;runtime' with a Developer ID identity for notarized distribution; ad-hoc signing must leave this empty.")
option(ALCEDO_MACOS_CODESIGN_TIMESTAMP
       "Request a trusted timestamp when signing the macOS bundle (recommended for Developer ID notarization)."
       OFF)
set(ALCEDO_QT_PREFIX ""
    CACHE PATH
    "Optional Qt installation prefix for macOS packaging builds (contains bin/, lib/cmake/Qt6, plugins/, and qml/).")
if(NOT DEFINED ALCEDO_MACOS_BUNDLE_NAME OR
   "${ALCEDO_MACOS_BUNDLE_NAME}" STREQUAL "" OR
   "${ALCEDO_MACOS_BUNDLE_NAME}" STREQUAL "PuerhLab")
    set(ALCEDO_MACOS_BUNDLE_NAME "AlcedoStudio"
        CACHE STRING
        "Display/executable name for the packaged macOS .app bundle."
        FORCE)
else()
    set(ALCEDO_MACOS_BUNDLE_NAME "${ALCEDO_MACOS_BUNDLE_NAME}"
        CACHE STRING
        "Display/executable name for the packaged macOS .app bundle.")
endif()
if(NOT DEFINED ALCEDO_MACOS_BUNDLE_IDENTIFIER OR
   "${ALCEDO_MACOS_BUNDLE_IDENTIFIER}" STREQUAL "" OR
   "${ALCEDO_MACOS_BUNDLE_IDENTIFIER}" STREQUAL "studio.alcedo.AlcedoStudio")
    # Migrate away from the identifier used by legacy PuerhLab bundles. Those
    # bundles carried the bird icon, and macOS can reuse their cached Dock tile
    # during launch/termination when the identifier remains the same.
    set(ALCEDO_MACOS_BUNDLE_IDENTIFIER "studio.alcedo.Studio"
        CACHE STRING
        "Bundle identifier for the packaged macOS .app bundle."
        FORCE)
else()
    set(ALCEDO_MACOS_BUNDLE_IDENTIFIER "${ALCEDO_MACOS_BUNDLE_IDENTIFIER}"
        CACHE STRING
        "Bundle identifier for the packaged macOS .app bundle.")
endif()

function(alcedo_append_existing_prefix prefix)
    if(EXISTS "${prefix}")
        list(APPEND CMAKE_PREFIX_PATH "${prefix}")
        set(CMAKE_PREFIX_PATH "${CMAKE_PREFIX_PATH}" PARENT_SCOPE)
    endif()
endfunction()

set(_alcedo_qt_prefix_hint "")
if(ALCEDO_QT_PREFIX)
    file(TO_CMAKE_PATH "${ALCEDO_QT_PREFIX}" _alcedo_qt_prefix_hint)
    if(EXISTS "${_alcedo_qt_prefix_hint}")
        list(PREPEND CMAKE_PREFIX_PATH "${_alcedo_qt_prefix_hint}")
    else()
        message(WARNING "ALCEDO_QT_PREFIX does not exist: ${_alcedo_qt_prefix_hint}")
    endif()
endif()

alcedo_append_existing_prefix("/opt/homebrew")
alcedo_append_existing_prefix("/opt/homebrew/opt/qt")
alcedo_append_existing_prefix("/opt/homebrew/opt/opencv")
alcedo_append_existing_prefix("/opt/homebrew/opt/opencolorio")
alcedo_append_existing_prefix("/opt/homebrew/opt/openimageio")
alcedo_append_existing_prefix("/opt/homebrew/opt/exiv2")
alcedo_append_existing_prefix("/opt/homebrew/opt/glib")
alcedo_append_existing_prefix("/opt/homebrew/opt/libraw")
alcedo_append_existing_prefix("/opt/homebrew/opt/xxhash")
alcedo_append_existing_prefix("/opt/homebrew/opt/duckdb")
alcedo_append_existing_prefix("/opt/homebrew/opt/little-cms2")
alcedo_append_existing_prefix("/opt/homebrew/opt/libarchive")
alcedo_append_existing_prefix("/opt/homebrew/opt/highway")
alcedo_append_existing_prefix("/opt/homebrew/opt/openblas")
alcedo_append_existing_prefix("/opt/homebrew/opt/gcc")

alcedo_append_existing_prefix("/usr/local")
alcedo_append_existing_prefix("/usr/local/opt/qt")
alcedo_append_existing_prefix("/usr/local/opt/opencv")
alcedo_append_existing_prefix("/usr/local/opt/opencolorio")
alcedo_append_existing_prefix("/usr/local/opt/openimageio")
alcedo_append_existing_prefix("/usr/local/opt/exiv2")
alcedo_append_existing_prefix("/usr/local/opt/glib")
alcedo_append_existing_prefix("/usr/local/opt/libraw")
alcedo_append_existing_prefix("/usr/local/opt/xxhash")
alcedo_append_existing_prefix("/usr/local/opt/duckdb")
alcedo_append_existing_prefix("/usr/local/opt/little-cms2")
alcedo_append_existing_prefix("/usr/local/opt/libarchive")
alcedo_append_existing_prefix("/usr/local/opt/highway")
alcedo_append_existing_prefix("/usr/local/opt/openblas")
alcedo_append_existing_prefix("/usr/local/opt/gcc")

set(ALCEDO_LIBRARY_HINTS "")
set(ALCEDO_INCLUDE_HINTS "")

foreach(_prefix IN LISTS CMAKE_PREFIX_PATH)
    if(EXISTS "${_prefix}")
        if(EXISTS "${_prefix}/lib")
            list(APPEND ALCEDO_LIBRARY_HINTS "${_prefix}/lib")
        endif()
        if(EXISTS "${_prefix}/include")
            list(APPEND ALCEDO_INCLUDE_HINTS "${_prefix}/include")
        endif()
    endif()
endforeach()

# Extra GCC runtime directories for libgfortran/libquadmath/libgcc_s.
# Homebrew gcc may place runtime dylibs in versioned subdirectories.
foreach(_gcc_prefix IN ITEMS "/opt/homebrew/opt/gcc" "/usr/local/opt/gcc")
    if(EXISTS "${_gcc_prefix}")
        if(EXISTS "${_gcc_prefix}/lib")
            list(APPEND ALCEDO_LIBRARY_HINTS "${_gcc_prefix}/lib")
        endif()

        file(GLOB _alcedo_gcc_runtime_dirs
            LIST_DIRECTORIES true
            "${_gcc_prefix}/lib/gcc/current"
            "${_gcc_prefix}/lib/gcc/*"
        )
        foreach(_dir IN LISTS _alcedo_gcc_runtime_dirs)
            if(IS_DIRECTORY "${_dir}")
                list(APPEND ALCEDO_LIBRARY_HINTS "${_dir}")
            endif()
        endforeach()
        unset(_alcedo_gcc_runtime_dirs)
    endif()
endforeach()

list(REMOVE_DUPLICATES ALCEDO_LIBRARY_HINTS)
list(REMOVE_DUPLICATES ALCEDO_INCLUDE_HINTS)



if (MSVC)
    # /utf-8: read every source as UTF-8 and store literals as UTF-8, whatever the code page of
    # the machine that builds the package.
    set(CMAKE_CXX_FLAGS_DEBUG "/Zi /utf-8 /arch:AVX /bigobj /W4 /external:anglebrackets /external:W0 /D_DEBUG /EHsc /openmp /Zc:preprocessor")
    set(CMAKE_CXX_FLAGS_RELEASE "/O2 /utf-8 /arch:AVX2 /bigobj /W4 /external:anglebrackets /external:W0 /EHsc /openmp /GL /Zc:preprocessor /MP")
    # add_link_options(/DEBUG)
    set(CMAKE_VS_USE_DEBUG_LIBRARIES "$<CONFIG:Debug,Custom>")
    if(ALCEDO_SANITIZER STREQUAL "address")
        # The STL container annotations of AddressSanitizer need every object of a binary built
        # with /fsanitize=address (LNK2038 annotate_vector / annotate_string). Third-party and
        # prebuilt libraries are not instrumented, so the annotations are off in every object.
        add_compile_definitions(_DISABLE_VECTOR_ANNOTATION _DISABLE_STRING_ANNOTATION)
        # /RTC and incremental linking do not work with /fsanitize=address.
        string(REGEX REPLACE "/RTC[1csu]*" "" CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG}")
        foreach(_alcedo_link_flags_var
                CMAKE_EXE_LINKER_FLAGS_DEBUG CMAKE_SHARED_LINKER_FLAGS_DEBUG
                CMAKE_MODULE_LINKER_FLAGS_DEBUG)
            string(REGEX REPLACE "/INCREMENTAL(:YES)?( |$)" " " ${_alcedo_link_flags_var}
                   "${${_alcedo_link_flags_var}}")
            string(APPEND ${_alcedo_link_flags_var} " /INCREMENTAL:NO")
        endforeach()
    endif()
    # FIXME: Hardcoded Qt path for Windows, consider making it configurable
    set(CMAKE_PREFIX_PATH "D:/misc/Qt/6.9.3/msvc2022_64/lib/cmake;${CMAKE_PREFIX_PATH}")
else()
    #set(CMAKE_CXX_FLAGS_INIT "-Wall -Wextra -Wpedantic -D_DEBUG -fopenmp -O2 -fsanitize=address -g")

    add_compile_options(-Wall -Wextra -Wpedantic)

    add_compile_options(
        $<$<CONFIG:Debug>:-g>
        $<$<CONFIG:Debug>:-O2>
        $<$<CONFIG:Debug>:-fno-omit-frame-pointer>
        $<$<CONFIG:Release>:-O3>
        $<$<CONFIG:Release>:-DNDEBUG>
    )

    if(APPLE)
        add_compile_definitions(__MACOSX_CORE__)
    endif()
endif()

# Qt6
set(ALCEDO_QT_COMPONENTS
    Core
    LinguistTools
    OpenGL
    Svg
    Widgets
    Quick
    Qml
    QuickControls2
    QuickDialogs2
    QuickEffects
    Network
)
if(ALCEDO_BUILD_TESTS)
    list(APPEND ALCEDO_QT_COMPONENTS Test QuickTest)
endif()
find_package(Qt6 REQUIRED COMPONENTS ${ALCEDO_QT_COMPONENTS})

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTOUIC ON)
set(CMAKE_AUTORCC ON)

# CUDA
set(ALCEDO_CUDA_ENABLED OFF)
if(ALCEDO_ENABLE_CUDA)
    find_package(CUDAToolkit QUIET)
endif()
if (ALCEDO_ENABLE_CUDA AND CUDAToolkit_FOUND)
    enable_language(CUDA)
    add_definitions(-DHAVE_CUDA)
    set(CMAKE_CUDA_RUNTIME_LIBRARY Shared)
    if(WIN32)
        # NVCC --relocatable-ptx reads library inputs with fatbinary as well as
        # the linker. fatbinary does not resolve bare .lib names through /LIBPATH.
        foreach(_cuda_library_list IN ITEMS CMAKE_CUDA_STANDARD_LIBRARIES CMAKE_CXX_STANDARD_LIBRARIES
                CMAKE_CUDA_RUNTIME_LIBRARY_LINK_OPTIONS_SHARED
                CMAKE_CUDA_RUNTIME_LIBRARY_LINK_OPTIONS_STATIC)
            if(_cuda_library_list MATCHES "_STANDARD_LIBRARIES$")
                separate_arguments(_cuda_library_names WINDOWS_COMMAND "${${_cuda_library_list}}")
            else()
                set(_cuda_library_names "${${_cuda_library_list}}")
            endif()
            set(_cuda_library_paths "")
            foreach(_cuda_library_name IN LISTS _cuda_library_names)
                unset(_cuda_library_path CACHE)
                find_file(_cuda_library_path NAMES "${_cuda_library_name}" "${_cuda_library_name}.lib"
                    PATHS "${CUDAToolkit_LIBRARY_DIR}" $ENV{LIB} NO_DEFAULT_PATH REQUIRED)
                list(APPEND _cuda_library_paths "${_cuda_library_path}")
            endforeach()
            if(_cuda_library_list MATCHES "_STANDARD_LIBRARIES$")
                list(JOIN _cuda_library_paths "\" \"" _cuda_quoted_libraries)
                if(_cuda_library_list STREQUAL "CMAKE_CXX_STANDARD_LIBRARIES")
                    set(ALCEDO_CUDA_DEVICE_LINK_STANDARD_LIBRARIES "\"${_cuda_quoted_libraries}\"")
                else()
                    set(${_cuda_library_list} "\"${_cuda_quoted_libraries}\"")
                endif()
            else()
                set(${_cuda_library_list} "${_cuda_library_paths}")
            endif()
        endforeach()
    endif()
    set(CMAKE_CUDA_ARCHITECTURES 60-real 61-real 70-real 75-real 80-real 86-real 86-virtual 89-real 90-real)
    include_directories(SYSTEM ${CUDAToolkit_INCLUDE_DIRS})
    add_compile_options($<$<AND:$<COMPILE_LANGUAGE:CUDA>,$<CONFIG:Release>>:-O3>)
    add_compile_options($<$<AND:$<COMPILE_LANGUAGE:CUDA>,$<CONFIG:Release>>:--use_fast_math>)
    add_compile_options($<$<AND:$<COMPILE_LANGUAGE:CUDA>,$<CONFIG:Release>>:--extra-device-vectorization>)
    add_compile_options($<$<AND:$<COMPILE_LANGUAGE:CUDA>,$<CONFIG:Debug>>:-G>)
    if(MSVC)
        add_compile_options($<$<COMPILE_LANGUAGE:CUDA>:-Xcompiler=/utf-8>)
        list(APPEND CMAKE_CUDA_HOST_COMPILER_OPTIONS /W4 /external:anglebrackets /external:W0 /D_DEBUG /EHsc /arch:AVX2 /openmp)
    endif()
    set(ALCEDO_CUDA_ENABLED ON)
elseif(ALCEDO_ENABLE_CUDA)
    message(STATUS "CUDA toolkit not found; building without CUDA backends.")
endif()

# Metal
set(ALCEDO_METAL_ENABLED OFF)
if(ALCEDO_ENABLE_METAL AND APPLE)
    add_compile_definitions(HAVE_METAL)
    set(ALCEDO_METAL_ENABLED ON)
elseif(ALCEDO_ENABLE_METAL)
    message(STATUS "Metal support is only available on Apple platforms; building without Metal backends.")
endif()

# OpenCL
set(ALCEDO_OPENCL_ENABLED OFF)
if(ALCEDO_ENABLE_OPENCL AND (WIN32 OR (UNIX AND NOT APPLE)))
    find_package(OpenCL QUIET)
endif()
if(ALCEDO_ENABLE_OPENCL AND (WIN32 OR (UNIX AND NOT APPLE)) AND OpenCL_FOUND)
    add_compile_definitions(HAVE_OPENCL)
    # HAVE_OPENCL is a project-wide feature definition because several public
    # image/editor headers expose OpenCL-backed types.  Those headers can be
    # parsed by targets that do not link OpenCL::OpenCL directly, so make the
    # package's header directory available at the directory scope as well as
    # through the imported link target.
    set(_alcedo_opencl_include_dirs "${OpenCL_INCLUDE_DIRS}")
    if(TARGET OpenCL::OpenCL)
        get_target_property(_alcedo_opencl_target_include_dirs
            OpenCL::OpenCL INTERFACE_INCLUDE_DIRECTORIES)
        if(_alcedo_opencl_target_include_dirs)
            list(APPEND _alcedo_opencl_include_dirs
                ${_alcedo_opencl_target_include_dirs})
        endif()
    endif()
    list(REMOVE_DUPLICATES _alcedo_opencl_include_dirs)
    # Not on Windows (#1197): there the OpenCL headers are in the vcpkg include directory, which
    # also holds the headers of the vcpkg LibRaw port. A directory-scope include comes before the
    # bundled LibRaw of every target, so the code would compile against the wrong LibRaw. Windows
    # targets get the OpenCL headers through OpenCL::OpenCL.
    if(_alcedo_opencl_include_dirs AND NOT WIN32)
        include_directories(SYSTEM ${_alcedo_opencl_include_dirs})
    endif()
    unset(_alcedo_opencl_include_dirs)
    unset(_alcedo_opencl_target_include_dirs)
    set(ALCEDO_OPENCL_ENABLED ON)
elseif(ALCEDO_ENABLE_OPENCL AND NOT WIN32 AND NOT (UNIX AND NOT APPLE))
    message(STATUS "The OpenCL editor backend requires Windows or Linux.")
elseif(ALCEDO_ENABLE_OPENCL)
    message(STATUS "OpenCL SDK/ICD loader not found; building without OpenCL support.")
endif()

# Vulkan compute backend (#1036, docs/roadmap/alcedo_studio/edit/vulkan_compute_backend_plan.md).
# ON by default on Windows (user decision 2026-11-28) and on macOS (user decision 2026-11-30,
# phase VK24: Vulkan through MoltenVK, next to Metal). The Linux build has no Vulkan path yet, so
# the option is OFF there. The build needs slangc and spirv-val of the Vulkan SDK, volk, and
# VulkanMemoryAllocator: vcpkg on Windows; on macOS Homebrew (vulkan-volk, molten-vk,
# spirv-tools) and scripts/install_vulkan_tools_macos.sh (Slang and VMA) in ALCEDO_VULKAN_TOOLS_DIR.
# volk loads the Vulkan loader (or the MoltenVK of a macOS package) at run time, so the build does
# not link it.
if(WIN32 OR APPLE)
    set(_alcedo_vulkan_default ON)
else()
    set(_alcedo_vulkan_default OFF)
endif()
option(ALCEDO_ENABLE_VULKAN "Enable the Vulkan compute backend." ${_alcedo_vulkan_default})
unset(_alcedo_vulkan_default)
set(ALCEDO_VULKAN_TOOLS_DIR "$ENV{ALCEDO_VULKAN_TOOLS_DIR}" CACHE PATH
    "macOS: folder of scripts/install_vulkan_tools_macos.sh (slang/ and vma/).")
set(ALCEDO_VULKAN_ENABLED OFF)
if(ALCEDO_ENABLE_VULKAN)
    if(NOT WIN32 AND ALCEDO_VULKAN_TOOLS_DIR)
        list(APPEND CMAKE_PREFIX_PATH "${ALCEDO_VULKAN_TOOLS_DIR}/vma")
        list(APPEND CMAKE_PROGRAM_PATH "${ALCEDO_VULKAN_TOOLS_DIR}/slang/bin")
    endif()
    find_package(volk CONFIG REQUIRED)
    find_package(VulkanMemoryAllocator CONFIG REQUIRED)
    add_compile_definitions(HAVE_VULKAN)
    set(ALCEDO_VULKAN_ENABLED ON)
endif()
# The Vulkan editor: Qt Quick on Vulkan on Windows (VK18), Qt Quick on Metal with the frame images
# as Metal textures on macOS (VK24, needs the Metal build for metal-cpp).
set(ALCEDO_VULKAN_EDITOR_ENABLED OFF)
if(ALCEDO_VULKAN_ENABLED AND (WIN32 OR (APPLE AND ALCEDO_ENABLE_METAL) OR (UNIX AND NOT APPLE)))
    set(ALCEDO_VULKAN_EDITOR_ENABLED ON)
endif()

# Dependencies
# GTest
if(ALCEDO_BUILD_TESTS)
    include(FetchContent)
    FetchContent_Declare(
      googletest
      URL https://github.com/google/googletest/archive/refs/tags/v1.17.0.zip
      DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    # For Windows: Prevent overriding the parent project's compiler/linker settings
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(googletest)
    enable_testing()
endif()

# OpenMP
if(APPLE AND CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang")
    find_program(ALCEDO_BREW_EXECUTABLE brew)
    if(ALCEDO_BREW_EXECUTABLE)
        execute_process(
            COMMAND "${ALCEDO_BREW_EXECUTABLE}" --prefix libomp
            OUTPUT_VARIABLE ALCEDO_LIBOMP_PREFIX
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET
        )
        if(ALCEDO_LIBOMP_PREFIX AND EXISTS "${ALCEDO_LIBOMP_PREFIX}")
            list(PREPEND CMAKE_PREFIX_PATH "${ALCEDO_LIBOMP_PREFIX}")
            # Keep stale CMake caches from linking a second libomp from /usr/local.
            set(OpenMP_libomp_LIBRARY "${ALCEDO_LIBOMP_PREFIX}/lib/libomp.dylib"
                CACHE FILEPATH "Homebrew libomp runtime library" FORCE)
            set(OpenMP_CXX_INCLUDE_DIR "${ALCEDO_LIBOMP_PREFIX}/include"
                CACHE PATH "Homebrew libomp include directory" FORCE)
        endif()
    endif()
endif()
find_package(OpenMP COMPONENTS CXX REQUIRED)

# Headers-only libraries
# UUID
add_library(stduuid INTERFACE)
target_include_directories(stduuid INTERFACE "${CMAKE_SOURCE_DIR}/alcedo_studio/third_party/stduuid")

# UUID
add_library(uuid_v4 INTERFACE)
target_include_directories(uuid_v4 INTERFACE "${CMAKE_SOURCE_DIR}/alcedo_studio/third_party/uuid_v4")

# utfcpp 
add_library(utfcpp INTERFACE)
target_include_directories(utfcpp INTERFACE "${CMAKE_SOURCE_DIR}/alcedo_studio/third_party/utfcpp")

# MurmurHash3
add_library(MurmurHash3 STATIC "${CMAKE_SOURCE_DIR}/alcedo_studio/third_party/murmurhash3/MurmurHash3.cpp")
set_target_properties(MurmurHash3 PROPERTIES 
    INTERFACE_INCLUDE_DIRECTORIES "${CMAKE_SOURCE_DIR}/alcedo_studio/third_party/murmurhash3"
)

# xxHash
# Prefer a package-provided CMake target, then fall back to the standard Linux
# pkg-config/module search paths. The latter is needed on distributions that
# ship libxxhash with a .pc file but no xxHashConfig.cmake package config.
find_package(xxHash CONFIG QUIET)
if(NOT TARGET xxHash AND NOT TARGET xxHash::xxhash AND NOT TARGET xxhash)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(ALCEDO_XXHASH QUIET IMPORTED_TARGET libxxhash)
    endif()

    if(TARGET PkgConfig::ALCEDO_XXHASH)
        add_library(xxHash INTERFACE)
        target_link_libraries(xxHash INTERFACE PkgConfig::ALCEDO_XXHASH)
    else()
        find_path(ALCEDO_XXHASH_INCLUDE_DIR NAMES xxhash.h)
        find_library(ALCEDO_XXHASH_LIBRARY NAMES xxhash)
        if(NOT ALCEDO_XXHASH_INCLUDE_DIR OR NOT ALCEDO_XXHASH_LIBRARY)
            message(FATAL_ERROR
                "xxHash was not found as a CMake package, pkg-config module, or standard library/header pair. "
                "Install the xxHash development package or set CMAKE_PREFIX_PATH.")
        endif()
        add_library(xxHash INTERFACE)
        target_include_directories(xxHash INTERFACE "${ALCEDO_XXHASH_INCLUDE_DIR}")
        target_link_libraries(xxHash INTERFACE "${ALCEDO_XXHASH_LIBRARY}")
    endif()
endif()

# Create a unified target 'xxHash' so the rest of the project can link to any
# supported package target spelling.
if(NOT TARGET xxHash)
    add_library(xxHash INTERFACE)
    if(TARGET xxHash::xxhash)
        target_link_libraries(xxHash INTERFACE xxHash::xxhash)
    elseif(TARGET xxhash)
        target_link_libraries(xxHash INTERFACE xxhash)
    else()
        message(FATAL_ERROR "xxHash package found but no known CMake target (xxHash::xxhash or xxhash) was defined.")
    endif()
endif()
# A few existing test manifests use the namespaced spelling directly. Keep it
# available even when the Linux fallback above had to create the unified target
# from pkg-config or find_library.
if(NOT TARGET xxHash::xxhash)
    add_library(xxHash::xxhash ALIAS xxHash)
endif()

# JSON  
add_library(JSON INTERFACE)
target_include_directories(JSON INTERFACE "${CMAKE_SOURCE_DIR}/alcedo_studio/third_party/nlohmann_json")


# Other libraries
# OpenCV
# OpenCV 5 split calib3d into geometry/calib/stereo/ptcloud; Alcedo only needs
# core image processing modules, so do not require the removed calib3d target.
find_package(OpenCV REQUIRED COMPONENTS core imgproc imgcodecs)

# Eigen3
find_package(Eigen3 CONFIG REQUIRED)

set(ALCEDO_OPENGL_GLX_ENABLED OFF)
if(WIN32 AND ALCEDO_OPENCL_ENABLED)
    find_package(OpenGL REQUIRED)
elseif(UNIX AND NOT APPLE AND ALCEDO_OPENCL_ENABLED)
    # Linux Qt installations may use either X11/GLX or Wayland/EGL. GLX is
    # optional here; the EGL bootstrap remains available when only EGL exists.
    find_package(OpenGL QUIET COMPONENTS GLX)
    if(OpenGL_GLX_FOUND)
        set(ALCEDO_OPENGL_GLX_ENABLED ON)
    endif()
endif()

# The editor RHI targets are built on every desktop platform and use both
# qt_add_shaders() and Qt private GUI headers, including the Linux OpenCL path.
find_package(Qt6 REQUIRED COMPONENTS ShaderTools GuiPrivate)

# Profiler/hwy/lcms2
# if (WIN32)
# find_package(easy_profiler REQUIRED)
# add_compile_definitions(HAS_EASY_PROFILER)
# endif()
find_package(hwy CONFIG REQUIRED)

# LibArchive reads the 7z (LZMA2) LUT packages in process. Windows: vcpkg
# `libarchive[lzma]`. macOS: Homebrew `libarchive` (keg-only; its prefix is in the
# search hints above). The macOS system library has no public headers.
find_package(LibArchive 3.6 REQUIRED)

if (WIN32)
find_package(lcms2 CONFIG REQUIRED)
elseif(APPLE)
    find_library(LCMS2_LIB NAMES lcms2 PATHS ${ALCEDO_LIBRARY_HINTS})
    find_path(LCMS2_INC NAMES lcms2.h PATHS ${ALCEDO_INCLUDE_HINTS})
    if(LCMS2_LIB AND LCMS2_INC)
        add_library(lcms2::lcms2 SHARED IMPORTED)
        set_target_properties(lcms2::lcms2 PROPERTIES IMPORTED_LOCATION "${LCMS2_LIB}" INTERFACE_INCLUDE_DIRECTORIES "${LCMS2_INC}")
    else()
        message(FATAL_ERROR "lcms2 not found. Install via Homebrew (little-cms2) or set CMAKE_PREFIX_PATH to its prefix.")
    endif()
elseif(UNIX)
    find_package(lcms2 CONFIG QUIET)
    if(NOT TARGET lcms2::lcms2 AND TARGET lcms2)
        add_library(lcms2::lcms2 ALIAS lcms2)
    endif()
    if(NOT TARGET lcms2::lcms2)
        find_package(PkgConfig QUIET)
        if(PkgConfig_FOUND)
            pkg_check_modules(ALCEDO_LCMS2 QUIET IMPORTED_TARGET lcms2)
        endif()
    endif()
    if(TARGET PkgConfig::ALCEDO_LCMS2)
        add_library(alcedo_lcms2 INTERFACE)
        target_link_libraries(alcedo_lcms2 INTERFACE PkgConfig::ALCEDO_LCMS2)
        add_library(lcms2::lcms2 ALIAS alcedo_lcms2)
    elseif(NOT TARGET lcms2::lcms2)
        find_library(ALCEDO_LCMS2_LIBRARY NAMES lcms2)
        find_path(ALCEDO_LCMS2_INCLUDE_DIR NAMES lcms2.h)
        if(ALCEDO_LCMS2_LIBRARY AND ALCEDO_LCMS2_INCLUDE_DIR)
            add_library(lcms2::lcms2 SHARED IMPORTED)
            set_target_properties(lcms2::lcms2 PROPERTIES
                IMPORTED_LOCATION "${ALCEDO_LCMS2_LIBRARY}"
                INTERFACE_INCLUDE_DIRECTORIES "${ALCEDO_LCMS2_INCLUDE_DIR}")
        else()
            message(FATAL_ERROR
                "LittleCMS (lcms2) was not found as a CMake package, pkg-config module, "
                "or standard library/header pair. Install the lcms2 development package "
                "or set CMAKE_PREFIX_PATH.")
        endif()
    endif()
endif()

# zlib inflates PNG iCCP profiles for the raster color description reader.
find_package(ZLIB REQUIRED)

# TurboJPEG decodes raster JPEG input with DCT scaling.
find_package(libjpeg-turbo CONFIG REQUIRED)

# OpenColorIO
find_package(OpenColorIO CONFIG REQUIRED)
if (TARGET OpenColorIO::OpenColorIO)
    add_library(OpenColorIO ALIAS OpenColorIO::OpenColorIO)
else()
    find_library(OCIO_LIB NAMES OpenColorIO PATHS ${ALCEDO_LIBRARY_HINTS})
    find_path(OCIO_INC NAMES OpenColorIO/OpenColorIO.h PATHS ${ALCEDO_INCLUDE_HINTS})
    if(OCIO_LIB AND OCIO_INC)
        add_library(OpenColorIO SHARED IMPORTED)
        set_target_properties(OpenColorIO PROPERTIES IMPORTED_LOCATION "${OCIO_LIB}" INTERFACE_INCLUDE_DIRECTORIES "${OCIO_INC}")
    else()
        message(FATAL_ERROR "OpenColorIO not found. Install via Homebrew (opencolorio) or set CMAKE_PREFIX_PATH to its prefix.")
    endif()
endif()
   
# OpenImageIO
find_package(OpenImageIO CONFIG QUIET)
if (NOT TARGET OpenImageIO::OpenImageIO)
    if (TARGET OpenImageIO)
        add_library(OpenImageIO::OpenImageIO ALIAS OpenImageIO)
    else()
        find_library(OPENIMAGEIO_LIB NAMES OpenImageIO PATHS ${ALCEDO_LIBRARY_HINTS})
        find_path(OPENIMAGEIO_INC NAMES OpenImageIO/imageio.h PATHS ${ALCEDO_INCLUDE_HINTS})
        if(OPENIMAGEIO_LIB AND OPENIMAGEIO_INC)
            add_library(OpenImageIO::OpenImageIO SHARED IMPORTED)
            set_target_properties(OpenImageIO::OpenImageIO PROPERTIES
                IMPORTED_LOCATION "${OPENIMAGEIO_LIB}"
                INTERFACE_INCLUDE_DIRECTORIES "${OPENIMAGEIO_INC}"
            )
        else()
            message(FATAL_ERROR "OpenImageIO not found. Install via Homebrew (openimageio) or set CMAKE_PREFIX_PATH to its prefix.")
        endif()
    endif()
endif()

# Exiv2
find_package(Exiv2 QUIET CONFIG)
if (TARGET Exiv2::Exiv2 AND NOT TARGET Exiv2)
    add_library(Exiv2 ALIAS Exiv2::Exiv2)
elseif(WIN32)
    add_library(Exiv2 SHARED IMPORTED)
    set_target_properties(Exiv2 PROPERTIES
        # Exiv2 exposes STL containers: Debug consumers need the matching MSVC iterator ABI.
        IMPORTED_LOCATION_DEBUG "${CMAKE_SOURCE_DIR}/alcedo_studio/third_party/exiv2_x64-windows/debug/bin/exiv2.dll"
        IMPORTED_IMPLIB_DEBUG "${CMAKE_SOURCE_DIR}/alcedo_studio/third_party/exiv2_x64-windows/debug/lib/exiv2.lib"
        IMPORTED_LOCATION "${CMAKE_SOURCE_DIR}/alcedo_studio/third_party/exiv2_x64-windows/bin/exiv2.dll"
        IMPORTED_IMPLIB "${CMAKE_SOURCE_DIR}/alcedo_studio/third_party/exiv2_x64-windows/lib/exiv2.lib"
        INTERFACE_INCLUDE_DIRECTORIES "${CMAKE_SOURCE_DIR}/alcedo_studio/third_party/exiv2_x64-windows/include"
    )
else()
  find_library(EXIV2_LIB NAMES exiv2 PATHS ${ALCEDO_LIBRARY_HINTS})
  find_path(EXIV2_INC NAMES exiv2/exiv2.hpp PATHS ${ALCEDO_INCLUDE_HINTS})
  if(EXIV2_LIB AND EXIV2_INC)
    add_library(Exiv2 SHARED IMPORTED)
    set_target_properties(Exiv2 PROPERTIES IMPORTED_LOCATION "${EXIV2_LIB}" INTERFACE_INCLUDE_DIRECTORIES "${EXIV2_INC}")
  else()
    message(FATAL_ERROR "Exiv2 not found. Install via Homebrew (exiv2) or set CMAKE_PREFIX_PATH to its prefix.")
  endif()
endif()

# DuckDB API
if (WIN32)
    find_path(DUCKDB_INC NAMES duckdb.h PATHS ${ALCEDO_INCLUDE_HINTS})
    find_library(DUCKDB_LIB NAMES duckdb PATHS ${ALCEDO_LIBRARY_HINTS})
    if(DUCKDB_INC AND DUCKDB_LIB)
        add_library(DuckDB UNKNOWN IMPORTED)
        set_target_properties(DuckDB PROPERTIES
            IMPORTED_LOCATION "${DUCKDB_LIB}"
            INTERFACE_INCLUDE_DIRECTORIES "${DUCKDB_INC}")
    elseif(EXISTS "${CMAKE_SOURCE_DIR}/alcedo_studio/third_party/libduckdb-windows/duckdb.lib")
        add_library(DuckDB SHARED IMPORTED)
        set_target_properties(DuckDB PROPERTIES
            IMPORTED_LOCATION "${CMAKE_SOURCE_DIR}/alcedo_studio/third_party/libduckdb-windows/duckdb.dll"
            IMPORTED_IMPLIB "${CMAKE_SOURCE_DIR}/alcedo_studio/third_party/libduckdb-windows/duckdb.lib"
            INTERFACE_INCLUDE_DIRECTORIES "${CMAKE_SOURCE_DIR}/alcedo_studio/third_party/libduckdb-windows")
    else()
        message(FATAL_ERROR "DuckDB not found. Install vcpkg package `duckdb` or provide alcedo_studio/third_party/libduckdb-windows.")
    endif()
else()        
  find_path(DUCKDB_INC NAMES duckdb.h PATHS ${ALCEDO_INCLUDE_HINTS})
  find_library(DUCKDB_LIB NAMES duckdb PATHS ${ALCEDO_LIBRARY_HINTS})
  if(DUCKDB_INC AND DUCKDB_LIB)
    add_library(DuckDB SHARED IMPORTED)
    set_target_properties(DuckDB PROPERTIES IMPORTED_LOCATION "${DUCKDB_LIB}" INTERFACE_INCLUDE_DIRECTORIES "${DUCKDB_INC}")
  else()
    message(FATAL_ERROR "DuckDB not found. Install via Homebrew (duckdb) or set CMAKE_PREFIX_PATH to its prefix.")
  endif()
endif()

set(ALCEDO_DUCKDB_VSS_EXTENSION ""
    CACHE FILEPATH "DuckDB VSS extension matching the bundled DuckDB runtime.")
set(ALCEDO_DUCKDB_FTS_EXTENSION ""
    CACHE FILEPATH "DuckDB FTS extension matching the bundled DuckDB runtime.")
set(ALCEDO_DUCKDB_EXTENSION_VERSION ""
    CACHE STRING "DuckDB extension version matching the bundled DuckDB runtime. Defaults to the detected duckdb CLI version.")
option(ALCEDO_DUCKDB_AUTO_INSTALL_EXTENSIONS
       "Use the duckdb CLI to install required DuckDB extensions into the build tree when they are not already cached."
       ON)

find_program(ALCEDO_DUCKDB_CLI NAMES duckdb)

if(ALCEDO_DUCKDB_CLI)
    execute_process(
        COMMAND "${ALCEDO_DUCKDB_CLI}" --version
        OUTPUT_VARIABLE _alcedo_duckdb_cli_version_output
        ERROR_QUIET
        OUTPUT_STRIP_TRAILING_WHITESPACE
    )
    string(REGEX MATCH "v[0-9]+\\.[0-9]+\\.[0-9]+"
           _alcedo_duckdb_cli_extension_version
           "${_alcedo_duckdb_cli_version_output}")
    if(_alcedo_duckdb_cli_extension_version AND
       (NOT ALCEDO_DUCKDB_EXTENSION_VERSION OR
        (APPLE AND ALCEDO_DUCKDB_EXTENSION_VERSION STREQUAL "v1.2.1")))
        set(ALCEDO_DUCKDB_EXTENSION_VERSION "${_alcedo_duckdb_cli_extension_version}"
            CACHE STRING "DuckDB extension version matching the bundled DuckDB runtime. Defaults to the detected duckdb CLI version." FORCE)
    endif()
    unset(_alcedo_duckdb_cli_extension_version)
    unset(_alcedo_duckdb_cli_version_output)
endif()

function(alcedo_find_cached_duckdb_extension output_var extension_file_name)
    set(_duckdb_extension_platform "")
    if(WIN32)
        set(_duckdb_extension_platform "windows_amd64")
    elseif(APPLE)
        if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm64|aarch64)$")
            set(_duckdb_extension_platform "osx_arm64")
        else()
            set(_duckdb_extension_platform "osx_amd64")
        endif()
    endif()

    if(NOT _duckdb_extension_platform OR NOT ALCEDO_DUCKDB_EXTENSION_VERSION)
        return()
    endif()

    set(_duckdb_extension_home_dirs "")
    if(DEFINED ENV{USERPROFILE})
        file(TO_CMAKE_PATH "$ENV{USERPROFILE}" _duckdb_userprofile)
        list(APPEND _duckdb_extension_home_dirs "${_duckdb_userprofile}")
    endif()
    if(DEFINED ENV{HOME})
        file(TO_CMAKE_PATH "$ENV{HOME}" _duckdb_home)
        list(APPEND _duckdb_extension_home_dirs "${_duckdb_home}")
    endif()
    list(REMOVE_DUPLICATES _duckdb_extension_home_dirs)

    foreach(_duckdb_home_dir IN LISTS _duckdb_extension_home_dirs)
        set(_duckdb_extension_candidate
            "${_duckdb_home_dir}/.duckdb/extensions/${ALCEDO_DUCKDB_EXTENSION_VERSION}/${_duckdb_extension_platform}/${extension_file_name}")
        if(EXISTS "${_duckdb_extension_candidate}")
            set(${output_var} "${_duckdb_extension_candidate}" PARENT_SCOPE)
            return()
        endif()
    endforeach()
endfunction()

function(alcedo_install_duckdb_extension output_var extension_name extension_file_name)
    if(NOT ALCEDO_DUCKDB_AUTO_INSTALL_EXTENSIONS OR NOT ALCEDO_DUCKDB_CLI)
        return()
    endif()

    set(_duckdb_extension_install_dir "${CMAKE_BINARY_DIR}/duckdb_extensions")
    file(MAKE_DIRECTORY "${_duckdb_extension_install_dir}")
    file(TO_CMAKE_PATH "${_duckdb_extension_install_dir}" _duckdb_extension_install_dir_sql)
    string(REPLACE "'" "''" _duckdb_extension_install_dir_sql
           "${_duckdb_extension_install_dir_sql}")

    execute_process(
        COMMAND "${ALCEDO_DUCKDB_CLI}" -c
                "SET extension_directory='${_duckdb_extension_install_dir_sql}'; INSTALL ${extension_name};"
        RESULT_VARIABLE _duckdb_extension_install_result
        OUTPUT_VARIABLE _duckdb_extension_install_output
        ERROR_VARIABLE _duckdb_extension_install_error
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_STRIP_TRAILING_WHITESPACE
    )
    if(NOT _duckdb_extension_install_result EQUAL 0)
        message(WARNING
            "Failed to install DuckDB ${extension_name} extension with ${ALCEDO_DUCKDB_CLI}: "
            "${_duckdb_extension_install_error}")
        return()
    endif()

    file(GLOB_RECURSE _duckdb_installed_extension
         "${_duckdb_extension_install_dir}/${extension_file_name}")
    if(_duckdb_installed_extension)
        list(GET _duckdb_installed_extension 0 _duckdb_installed_extension_path)
        set(${output_var} "${_duckdb_installed_extension_path}" PARENT_SCOPE)
    endif()
endfunction()

if(NOT ALCEDO_DUCKDB_VSS_EXTENSION AND DEFINED ENV{ALCEDO_DUCKDB_VSS_EXTENSION})
    set(ALCEDO_DUCKDB_VSS_EXTENSION "$ENV{ALCEDO_DUCKDB_VSS_EXTENSION}"
        CACHE FILEPATH "DuckDB VSS extension matching the bundled DuckDB runtime." FORCE)
endif()
if(NOT ALCEDO_DUCKDB_FTS_EXTENSION AND DEFINED ENV{ALCEDO_DUCKDB_FTS_EXTENSION})
    set(ALCEDO_DUCKDB_FTS_EXTENSION "$ENV{ALCEDO_DUCKDB_FTS_EXTENSION}"
        CACHE FILEPATH "DuckDB FTS extension matching the bundled DuckDB runtime." FORCE)
endif()
if(WIN32)
    set(_alcedo_bundled_duckdb_extension_dir
        "${CMAKE_SOURCE_DIR}/alcedo_studio/third_party/libduckdb-windows/extensions")
    if(NOT ALCEDO_DUCKDB_VSS_EXTENSION AND EXISTS "${_alcedo_bundled_duckdb_extension_dir}/vss.duckdb_extension")
        set(ALCEDO_DUCKDB_VSS_EXTENSION
            "${_alcedo_bundled_duckdb_extension_dir}/vss.duckdb_extension"
            CACHE FILEPATH "DuckDB VSS extension matching the bundled Windows DuckDB runtime." FORCE)
    endif()
    if(NOT ALCEDO_DUCKDB_FTS_EXTENSION AND EXISTS "${_alcedo_bundled_duckdb_extension_dir}/fts.duckdb_extension")
        set(ALCEDO_DUCKDB_FTS_EXTENSION
            "${_alcedo_bundled_duckdb_extension_dir}/fts.duckdb_extension"
            CACHE FILEPATH "DuckDB FTS extension matching the bundled Windows DuckDB runtime." FORCE)
    endif()
endif()
if(NOT ALCEDO_DUCKDB_VSS_EXTENSION)
    alcedo_find_cached_duckdb_extension(_alcedo_cached_vss_duckdb_extension vss.duckdb_extension)
    if(_alcedo_cached_vss_duckdb_extension)
        set(ALCEDO_DUCKDB_VSS_EXTENSION "${_alcedo_cached_vss_duckdb_extension}"
            CACHE FILEPATH "DuckDB VSS extension matching the bundled DuckDB runtime." FORCE)
    endif()
endif()
if(NOT ALCEDO_DUCKDB_FTS_EXTENSION)
    alcedo_find_cached_duckdb_extension(_alcedo_cached_fts_duckdb_extension fts.duckdb_extension)
    if(_alcedo_cached_fts_duckdb_extension)
        set(ALCEDO_DUCKDB_FTS_EXTENSION "${_alcedo_cached_fts_duckdb_extension}"
            CACHE FILEPATH "DuckDB FTS extension matching the bundled DuckDB runtime." FORCE)
    endif()
endif()
if(WIN32 OR APPLE)
    if(NOT EXISTS "${ALCEDO_DUCKDB_VSS_EXTENSION}")
        alcedo_install_duckdb_extension(_alcedo_installed_vss_duckdb_extension vss vss.duckdb_extension)
        if(_alcedo_installed_vss_duckdb_extension)
            set(ALCEDO_DUCKDB_VSS_EXTENSION "${_alcedo_installed_vss_duckdb_extension}"
                CACHE FILEPATH "DuckDB VSS extension matching the bundled DuckDB runtime." FORCE)
        endif()
    endif()
    if(NOT EXISTS "${ALCEDO_DUCKDB_FTS_EXTENSION}")
        alcedo_install_duckdb_extension(_alcedo_installed_fts_duckdb_extension fts fts.duckdb_extension)
        if(_alcedo_installed_fts_duckdb_extension)
            set(ALCEDO_DUCKDB_FTS_EXTENSION "${_alcedo_installed_fts_duckdb_extension}"
                CACHE FILEPATH "DuckDB FTS extension matching the bundled DuckDB runtime." FORCE)
        endif()
    endif()
endif()
if(WIN32)
    if(NOT ALCEDO_DUCKDB_VSS_EXTENSION)
        set(ALCEDO_DUCKDB_VSS_EXTENSION
            "${CMAKE_SOURCE_DIR}/alcedo_studio/third_party/libduckdb-windows/extensions/vss.duckdb_extension"
            CACHE FILEPATH "DuckDB VSS extension matching the bundled Windows DuckDB runtime." FORCE)
    endif()
    if(NOT ALCEDO_DUCKDB_FTS_EXTENSION)
        set(ALCEDO_DUCKDB_FTS_EXTENSION
            "${CMAKE_SOURCE_DIR}/alcedo_studio/third_party/libduckdb-windows/extensions/fts.duckdb_extension"
            CACHE FILEPATH "DuckDB FTS extension matching the bundled Windows DuckDB runtime." FORCE)
    endif()
endif()
if(WIN32 OR APPLE)
    if(NOT EXISTS "${ALCEDO_DUCKDB_VSS_EXTENSION}")
        message(FATAL_ERROR
            "DuckDB VSS extension is required for semantic search. "
            "Set ALCEDO_DUCKDB_VSS_EXTENSION to a vss.duckdb_extension file that matches the DuckDB runtime, "
            "or install it with `duckdb -c \"INSTALL vss;\"`.")
    endif()
    if(NOT EXISTS "${ALCEDO_DUCKDB_FTS_EXTENSION}")
        message(FATAL_ERROR
            "DuckDB FTS extension is required for offline full-text search. "
            "Install it with `duckdb -c \"INSTALL fts;\"`, then set ALCEDO_DUCKDB_FTS_EXTENSION "
            "to the matching fts.duckdb_extension file, or run scripts/package_windows.ps1 to prepare it automatically.")
    endif()
endif()

# Modules
set(ALCEDO_DEFAULT_TEST_RES_DIR "${CMAKE_SOURCE_DIR}/alcedo_studio/tests/resources")
set(TEST_RES_DIR "${ALCEDO_DEFAULT_TEST_RES_DIR}" CACHE PATH "Path to test resources")
if(NOT EXISTS "${TEST_RES_DIR}")
    message(WARNING
        "Configured TEST_RES_DIR does not exist: ${TEST_RES_DIR}. "
        "Falling back to ${ALCEDO_DEFAULT_TEST_RES_DIR}.")
    set(TEST_RES_DIR "${ALCEDO_DEFAULT_TEST_RES_DIR}" CACHE PATH "Path to test resources" FORCE)
endif()
file(TO_CMAKE_PATH "${TEST_RES_DIR}" TEST_RES_DIR)
add_compile_definitions(
    TEST_DB_PATH=\"${TEST_RES_DIR}/temp_folder/test.db\"
    TEST_META_PATH=\"${TEST_RES_DIR}/temp_folder/meta.json\"
    TEST_IMG_PATH=\"${TEST_RES_DIR}/sample_images\"
    TEST_PROFILER_OUTPUT_PATH=\"${TEST_RES_DIR}/temp_folder/test_profile.prof\"
    CONFIG_PATH=\"${CMAKE_SOURCE_DIR}/alcedo_studio/src/config/\"
)
if(ALCEDO_ENABLE_BRUSH_MASK)
    add_compile_definitions(ALCEDO_ENABLE_BRUSH_MASK)
endif()

include(GNUInstallDirs)

# LUTs are not part of the application: official LUTs are signed packages that
# Settings downloads into the user's library (~/.alcedo/luts by default; see
# docs/lut-package-system.md). An install prefix reused from an older build can
# still hold the previously bundled LUT folder, so the install removes it.
function(alcedo_remove_installed_lut_payloads destination)
    install(CODE
        "file(REMOVE_RECURSE \"\${CMAKE_INSTALL_PREFIX}/${destination}\")"
    )
endfunction()

function(alcedo_install_duckdb_extensions destination)
    set(_alcedo_duckdb_extensions "")
    if(ALCEDO_DUCKDB_VSS_EXTENSION AND EXISTS "${ALCEDO_DUCKDB_VSS_EXTENSION}")
        list(APPEND _alcedo_duckdb_extensions "${ALCEDO_DUCKDB_VSS_EXTENSION}")
    endif()
    if(ALCEDO_DUCKDB_FTS_EXTENSION AND EXISTS "${ALCEDO_DUCKDB_FTS_EXTENSION}")
        list(APPEND _alcedo_duckdb_extensions "${ALCEDO_DUCKDB_FTS_EXTENSION}")
    endif()
    if(_alcedo_duckdb_extensions)
        install(FILES ${_alcedo_duckdb_extensions} DESTINATION "${destination}/duckdb_extensions")
    endif()
endfunction()

# Ship DemosaicNet weight files next to the executable under config/models/.
# This is distinct from the per-user AI download cache at <exe>/model/, which
# must never be packaged (see REMOVE_RECURSE of that directory on macOS).
# Missing weights are a hard configure/package error: Neural Engine demosaic
# must work out of the box on clean user machines.
function(alcedo_install_demosaicnet_models config_dir destination)
    set(_alcedo_demosaicnet_models "")
    foreach(_alcedo_model_name IN ITEMS bayer.safetensors xtrans.safetensors)
        set(_alcedo_model_path "${config_dir}/models/${_alcedo_model_name}")
        if(NOT EXISTS "${_alcedo_model_path}")
            message(FATAL_ERROR
                "[alcedo] Required DemosaicNet weight missing: ${_alcedo_model_path}\n"
                "  Expected checked-in files under alcedo_studio/src/config/models/ "
                "(bayer.safetensors, xtrans.safetensors). Cannot package without them.")
        endif()
        # Reject Git LFS pointer stubs and truncated checkouts (~130 bytes).
        file(SIZE "${_alcedo_model_path}" _alcedo_model_size)
        if(_alcedo_model_size LESS 10240)
            message(FATAL_ERROR
                "[alcedo] DemosaicNet weight looks incomplete (${_alcedo_model_size} bytes): "
                "${_alcedo_model_path}\n"
                "  Run `git lfs pull` if applicable, or restore the real safetensors blob.")
        endif()
        list(APPEND _alcedo_demosaicnet_models "${_alcedo_model_path}")
    endforeach()
    install(FILES ${_alcedo_demosaicnet_models} DESTINATION "${destination}/config/models")
endfunction()

# Film print resources (docs/roadmap/alcedo_studio/edit/film_print_drt_plan.md, section 4). They are
# not in Git. A release build names the output directory of build_product_resources.py of
# alcedo-film-lab, and the installer ships an unchanged copy under config/film_print/.
set(ALCEDO_FILM_PRINT_RESOURCE_DIR "" CACHE PATH
    "Directory with manifest.json of the film print resources. Empty: the install tree has none.")
set(ALCEDO_FILM_PRINT_EXPECTED_DIR "" CACHE PATH
    "Directory with the lab values of FilmPrintTablesTest. Test input only; never installed.")
function(alcedo_install_film_print_resources destination)
    if("${ALCEDO_FILM_PRINT_RESOURCE_DIR}" STREQUAL "")
        return()
    endif()
    include("${CMAKE_SOURCE_DIR}/scripts/cmake/verify_film_print_resources.cmake")
    set(_alcedo_film_print_files "")
    foreach(_alcedo_file IN ITEMS manifest.json film_stock_bundle.bin film_print_setup.bin
            film_reflectance_table.bin)
        set(_alcedo_path "${ALCEDO_FILM_PRINT_RESOURCE_DIR}/${_alcedo_file}")
        if(NOT EXISTS "${_alcedo_path}")
            message(FATAL_ERROR "[alcedo] Film print resource missing: ${_alcedo_path}")
        endif()
        list(APPEND _alcedo_film_print_files "${_alcedo_path}")
    endforeach()
    install(FILES ${_alcedo_film_print_files} DESTINATION "${destination}/config/film_print")
endfunction()

# The GPU build owners provide the input files for each install inventory.
function(alcedo_install_gpu_asset_checksums source_root destination)
    set(ALCEDO_GPU_ASSET_SOURCE_ROOT "${source_root}")
    set(ALCEDO_GPU_ASSET_DESTINATION "${destination}")
    set(ALCEDO_GPU_ASSET_FILES "${ARGN}")
    string(MAKE_C_IDENTIFIER "${destination}" _script_name)
    set(_script "${CMAKE_CURRENT_BINARY_DIR}/install_gpu_checksums_${_script_name}.cmake")
    configure_file("${CMAKE_SOURCE_DIR}/scripts/cmake/install_gpu_asset_checksums.cmake.in"
        "${_script}" @ONLY)
    install(SCRIPT "${_script}")
endfunction()

function(alcedo_install_metal_runtime_libs destination)
    if(NOT ALCEDO_METAL_ENABLED)
        return()
    endif()
    if(NOT ALCEDO_METAL_RUNTIME_LIBS)
        message(FATAL_ERROR
            "[alcedo] ALCEDO_METAL_ENABLED but ALCEDO_METAL_RUNTIME_LIBS is empty. "
            "Metal shaders were not registered for packaging.")
    endif()
    # The bundle copy can contain libraries left by an earlier build. Install
    # exactly the registered libraries before writing their checksums.
    install(CODE "file(REMOVE_RECURSE \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${destination}\")")
    install(FILES ${ALCEDO_METAL_RUNTIME_LIBS} DESTINATION "${destination}")
    alcedo_install_gpu_asset_checksums("" "${destination}" ${ALCEDO_METAL_RUNTIME_LIBS})
endfunction()

# Install the OpenCL program sources under ${destination}/opencl, mirroring their
# paths below alcedo_studio/src. OpenClProgramLibrary treats a packaged shader
# directory as authoritative, so any source a program registers but the package
# omits fails at runtime with "failed to open source file". The .cl directories
# go in whole; the shared headers come from ALCEDO_OPENCL_PACKAGED_HEADERS, the
# same list that feeds the program source defines in src/opencl/CMakeLists.txt.
function(alcedo_install_opencl_sources destination)
    if(NOT ALCEDO_OPENCL_ENABLED)
        return()
    endif()
    set(_src_root "${CMAKE_SOURCE_DIR}/alcedo_studio/src")
    set(_sources "")
    foreach(_shader_dir IN ITEMS
            decoders/processor/operators/gpu/opencl_shader
            edit/runtime/lens/opencl/shader
            edit/scope/opencl_shader
            opencl/opencl_shader
            edit/runtime/opencl/shader)
        install(DIRECTORY "${_src_root}/${_shader_dir}/"
            DESTINATION "${destination}/opencl/${_shader_dir}")
        file(GLOB_RECURSE _shader_sources CONFIGURE_DEPENDS
            "${_src_root}/${_shader_dir}/*.cl" "${_src_root}/${_shader_dir}/*.h")
        list(APPEND _sources ${_shader_sources})
    endforeach()
    if(NOT ALCEDO_OPENCL_PACKAGED_HEADERS)
        message(FATAL_ERROR
            "[alcedo] ALCEDO_OPENCL_ENABLED but ALCEDO_OPENCL_PACKAGED_HEADERS is empty. "
            "OpenCL program headers were not registered for packaging.")
    endif()
    foreach(_header IN LISTS ALCEDO_OPENCL_PACKAGED_HEADERS)
        file(RELATIVE_PATH _rel_header "${_src_root}" "${_header}")
        if(IS_ABSOLUTE "${_rel_header}" OR _rel_header MATCHES "^\\.\\./")
            message(FATAL_ERROR "[alcedo] OpenCL header is outside alcedo_studio/src: ${_header}")
        endif()
        get_filename_component(_rel_dir "${_rel_header}" DIRECTORY)
        install(FILES "${_header}" DESTINATION "${destination}/opencl/${_rel_dir}")
        list(APPEND _sources "${_header}")
    endforeach()
    alcedo_install_gpu_asset_checksums("${_src_root}" "${destination}/opencl" ${_sources})
endfunction()

# Install the Vulkan kernel modules and their inventories under ${destination}/vulkan (#1036,
# VK19). VulkanShaderModuleRegistry selects a folder with runtime-assets.sha256 next to the
# executable and then reads no build folder, so the package is the only kernel source. The files
# are the global property ALCEDO_VULKAN_KERNEL_FILES of alcedo_add_slang_kernels; a stale folder of
# an earlier install is removed first, as for the Metal libraries.
function(alcedo_install_vulkan_kernels destination)
    if(NOT ALCEDO_VULKAN_ENABLED)
        return()
    endif()
    get_property(_kernel_files GLOBAL PROPERTY ALCEDO_VULKAN_KERNEL_FILES)
    if(NOT _kernel_files)
        message(FATAL_ERROR
            "[alcedo] ALCEDO_VULKAN_ENABLED but ALCEDO_VULKAN_KERNEL_FILES is empty. "
            "The Vulkan kernel groups were not registered for packaging.")
    endif()
    install(CODE "file(REMOVE_RECURSE \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${destination}/vulkan\")")
    install(FILES ${_kernel_files} DESTINATION "${destination}/vulkan")
    alcedo_install_gpu_asset_checksums("${ALCEDO_VULKAN_KERNEL_BUILD_ROOT}" "${destination}/vulkan"
        ${_kernel_files})
endfunction()

# Install MoltenVK as ${destination}/libMoltenVK.dylib (macOS bundle Contents/Frameworks; #1036,
# VK24). The package has no Vulkan loader: VulkanContext loads this library and takes
# vkGetInstanceProcAddr from it. The install name becomes @rpath/libMoltenVK.dylib, so the bundle
# names no folder of the build computer; the signing step of the bundle signs the file again.
function(alcedo_install_moltenvk destination)
    if(NOT ALCEDO_VULKAN_ENABLED)
        return()
    endif()
    find_library(ALCEDO_MOLTENVK_LIBRARY NAMES MoltenVK
        HINTS /opt/homebrew/opt/molten-vk/lib /usr/local/opt/molten-vk/lib "$ENV{VULKAN_SDK}/lib"
        DOC "libMoltenVK.dylib of the macOS package")
    if(NOT ALCEDO_MOLTENVK_LIBRARY)
        message(FATAL_ERROR
            "[alcedo] ALCEDO_VULKAN_ENABLED needs MoltenVK for the macOS package "
            "(brew install molten-vk), or set ALCEDO_MOLTENVK_LIBRARY.")
    endif()
    file(REAL_PATH "${ALCEDO_MOLTENVK_LIBRARY}" _moltenvk_real_path)
    install(FILES "${_moltenvk_real_path}" DESTINATION "${destination}" RENAME libMoltenVK.dylib)
    install(CODE
        "set(_alcedo_moltenvk \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${destination}/libMoltenVK.dylib\")
         execute_process(
             COMMAND install_name_tool -id @rpath/libMoltenVK.dylib \"\${_alcedo_moltenvk}\"
             RESULT_VARIABLE _alcedo_moltenvk_id_result)
         if(NOT _alcedo_moltenvk_id_result EQUAL 0)
             message(FATAL_ERROR \"Failed to set the install name of \${_alcedo_moltenvk}\")
         endif()
        ")
endfunction()

# Ship Alcedo LICENSE/NOTICE plus gathered third-party texts, including the
# QuickQanava BSD-3-Clause, vendored bezier MIT, and Tabler Icons MIT notices
# required for binary redistribution. @p destination is next to the Windows
# executable or inside the macOS bundle Resources directory so THIRD_PARTY_NOTICE.txt
# relative paths to third_party_licenses/ remain valid.
function(alcedo_install_legal_notices destination)
    set(_alcedo_notice_root "${CMAKE_SOURCE_DIR}")
    set(_alcedo_required_notices
        "${_alcedo_notice_root}/LICENSE"
        "${_alcedo_notice_root}/NOTICE"
        "${_alcedo_notice_root}/THIRD_PARTY_NOTICE.txt"
        "${_alcedo_notice_root}/third_party_licenses/QuickQanava-licence.txt"
        "${_alcedo_notice_root}/third_party_licenses/QuickQanava-bezier-LICENSE.txt"
        "${_alcedo_notice_root}/third_party_licenses/Tabler-Icons-LICENSE.txt"
    )
    foreach(_alcedo_notice IN LISTS _alcedo_required_notices)
        if(NOT EXISTS "${_alcedo_notice}")
            message(FATAL_ERROR
                "[alcedo] Required legal notice is missing: ${_alcedo_notice}")
        endif()
    endforeach()
    install(FILES
        "${_alcedo_notice_root}/LICENSE"
        "${_alcedo_notice_root}/NOTICE"
        "${_alcedo_notice_root}/THIRD_PARTY_NOTICE.txt"
        DESTINATION "${destination}"
    )
    install(DIRECTORY "${_alcedo_notice_root}/third_party_licenses/"
        DESTINATION "${destination}/third_party_licenses"
        FILES_MATCHING
            PATTERN "*"
    )
endfunction()

add_subdirectory(${CMAKE_SOURCE_DIR}/alcedo_studio/src/third_party)
if(DEFINED ALCEDO_LENSFUN_LIBRARY_DIR AND NOT "${ALCEDO_LENSFUN_LIBRARY_DIR}" STREQUAL "")
    list(APPEND CMAKE_BUILD_RPATH "${ALCEDO_LENSFUN_LIBRARY_DIR}")
endif()
# ALCEDO_SANITIZER instruments the first-party code below; the third-party code above is not.
if(ALCEDO_SANITIZER STREQUAL "address")
    if(MSVC)
        add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/fsanitize=address>)
        # The executables load the AddressSanitizer runtime DLL from the compiler directory;
        # alcedo_copy_linked_runtime_dlls searches it and copies the DLL next to them.
        get_filename_component(ALCEDO_SANITIZER_RUNTIME_DIR "${CMAKE_CXX_COMPILER}" DIRECTORY)
        if(NOT EXISTS "${ALCEDO_SANITIZER_RUNTIME_DIR}/clang_rt.asan_dynamic-x86_64.dll")
            message(FATAL_ERROR
                    "AddressSanitizer runtime DLL not found in ${ALCEDO_SANITIZER_RUNTIME_DIR}")
        endif()
    else()
        add_compile_options($<$<COMPILE_LANGUAGE:C,CXX,OBJC,OBJCXX>:-fsanitize=address>
                            $<$<COMPILE_LANGUAGE:C,CXX,OBJC,OBJCXX>:-fno-omit-frame-pointer>)
        add_link_options(-fsanitize=address)
    endif()
elseif(ALCEDO_SANITIZER STREQUAL "thread")
    add_compile_options($<$<COMPILE_LANGUAGE:C,CXX,OBJC,OBJCXX>:-fsanitize=thread>
                        $<$<COMPILE_LANGUAGE:C,CXX,OBJC,OBJCXX>:-fno-omit-frame-pointer>)
    add_link_options(-fsanitize=thread)
endif()
add_subdirectory(${CMAKE_SOURCE_DIR}/alcedo_studio/src)
if(ALCEDO_BUILD_TESTS)
    add_subdirectory(${CMAKE_SOURCE_DIR}/alcedo_studio/tests)
endif()

set(ALCEDO_MAIN_BIN alcedo_main)
if(TARGET ${ALCEDO_MAIN_BIN})
    if(APPLE AND ALCEDO_MACOS_BUNDLE)
        # Match the app bundle name to the QML module URI (Alcedo.Main)
        # so that Qt's QML deploy puts files in the correct bundle.
        set_target_properties(${ALCEDO_MAIN_BIN} PROPERTIES OUTPUT_NAME "${ALCEDO_MACOS_BUNDLE_NAME}")
        set_property(TARGET ${ALCEDO_MAIN_BIN} APPEND PROPERTY INSTALL_RPATH "@executable_path/../Frameworks")

        # macOS: install the .app bundle into the prefix root so that
        # CPack picks up the app bundle directly.
        install(TARGETS ${ALCEDO_MAIN_BIN}
            BUNDLE  DESTINATION .
            RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        )
        install(TARGETS alcedo_update_installer
            RUNTIME DESTINATION "${ALCEDO_MACOS_BUNDLE_NAME}.app/Contents/Helpers"
        )

        # Copy asset folders into Contents/MacOS/ (next to the executable)
        set(_config_dir "${CMAKE_SOURCE_DIR}/alcedo_studio/src/config")
        set(_alcedo_macos_app_bundle "${ALCEDO_MACOS_BUNDLE_NAME}.app")
        set(_bundle_macos_dest "${_alcedo_macos_app_bundle}/Contents/MacOS")
        set(_bundle_resources_dest "${_alcedo_macos_app_bundle}/Contents/Resources")
        set(_bundle_frameworks_dest "${_alcedo_macos_app_bundle}/Contents/Frameworks")
        # alcedo-cli sits beside the bundle executable so that `session start` finds it.
        install(TARGETS alcedo_cli RUNTIME DESTINATION "${_bundle_macos_dest}")
        if(TARGET alcedo_gpu_check)
            install(TARGETS alcedo_gpu_check RUNTIME DESTINATION "${_bundle_macos_dest}")
            set_property(TARGET alcedo_gpu_check APPEND PROPERTY INSTALL_RPATH
                "@executable_path/../Frameworks")
        endif()
        # The build-tree .app can accumulate downloaded runtime models while
        # testing. Do not ship that cache in release packages; models are
        # downloaded per user through the app.
        install(CODE
            "file(REMOVE_RECURSE \"\${CMAKE_INSTALL_PREFIX}/${_bundle_macos_dest}/model\")"
        )
        install(CODE
            "file(REMOVE_RECURSE \"\${CMAKE_INSTALL_PREFIX}/${_bundle_macos_dest}/duckdb_extensions\")"
        )
        install(DIRECTORY "${_config_dir}/fonts/" DESTINATION "${_bundle_macos_dest}/fonts")
        install(DIRECTORY "${_config_dir}/icc/" DESTINATION "${_bundle_macos_dest}/config/icc")
        install(DIRECTORY "${_config_dir}/lens_calib/" DESTINATION "${_bundle_macos_dest}/config/lens_calib")
        install(DIRECTORY "${_config_dir}/nikon_lens/" DESTINATION "${_bundle_macos_dest}/config/nikon_lens")
        alcedo_install_legal_notices("${_bundle_resources_dest}")
        alcedo_install_demosaicnet_models("${_config_dir}" "${_bundle_macos_dest}")
        alcedo_install_film_print_resources("${_bundle_macos_dest}")
        alcedo_remove_installed_lut_payloads("${_bundle_macos_dest}/LUTs")
        alcedo_install_opencl_sources("${_bundle_macos_dest}")
        alcedo_install_metal_runtime_libs("${_bundle_resources_dest}/metallib")
        # Vulkan through MoltenVK (#1036, VK24): the kernel folder next to the executable, as
        # ResolveVulkanKernelFolder expects, and MoltenVK in Frameworks.
        alcedo_install_vulkan_kernels("${_bundle_macos_dest}")
        alcedo_install_moltenvk("${_bundle_frameworks_dest}")
        alcedo_install_duckdb_extensions("${_bundle_resources_dest}")
        if(ALCEDO_BUILD_SEMANTIC_SIDECAR AND ALCEDO_MIND_BINARY)
            install(CODE
                "set(ALCEDO_MIND_BINARY \"${ALCEDO_MIND_BINARY}\")
                 set(ALCEDO_MIND_TARGET_DIR \"${ALCEDO_MIND_TARGET_DIR}\")
                 set(ALCEDO_MIND_DEST_DIR \"\${CMAKE_INSTALL_PREFIX}/${_bundle_macos_dest}\")
                 include(\"${CMAKE_SOURCE_DIR}/scripts/cmake/copy_semantic_sidecar.cmake\")
                "
            )
        endif()
        if(ALCEDO_ARIA2C_BINARY)
            install(PROGRAMS "${ALCEDO_ARIA2C_BINARY}"
                DESTINATION "${_bundle_macos_dest}"
            )
        endif()
        # ONNX Runtime of AI Denoise (decoders/CMakeLists.txt, DN10): the executable links
        # @rpath/libonnxruntime.1.24.4.dylib and finds it through @executable_path/../Frameworks.
        if(ALCEDO_ONNXRUNTIME_MACOS_LIBRARY)
            install(FILES "${ALCEDO_ONNXRUNTIME_MACOS_LIBRARY}"
                DESTINATION "${_bundle_frameworks_dest}")
        endif()
        if(DEFINED ALCEDO_LENSFUN_LIBRARY_DIR AND NOT "${ALCEDO_LENSFUN_LIBRARY_DIR}" STREQUAL "")
            set(_lensfun_soname_path "${ALCEDO_LENSFUN_LIBRARY_DIR}/liblensfun.2.dylib")
            file(REAL_PATH "${_lensfun_soname_path}" _lensfun_real_path)
            if(EXISTS "${_lensfun_real_path}")
                install(FILES "${_lensfun_real_path}"
                    DESTINATION "${_bundle_frameworks_dest}"
                    OPTIONAL
                )
                get_filename_component(_lensfun_real_name "${_lensfun_real_path}" NAME)
                if(NOT "${_lensfun_real_name}" STREQUAL "liblensfun.2.dylib")
                    install(CODE
                        "set(_frameworks_dir \"\${CMAKE_INSTALL_PREFIX}/${_bundle_frameworks_dest}\")
                         file(MAKE_DIRECTORY \"\${_frameworks_dir}\")
                         file(REMOVE \"\${_frameworks_dir}/liblensfun.2.dylib\")
                         execute_process(
                             COMMAND \"${CMAKE_COMMAND}\" -E create_symlink \"${_lensfun_real_name}\" \"\${_frameworks_dir}/liblensfun.2.dylib\"
                             RESULT_VARIABLE _alcedo_lensfun_symlink_result
                         )
                         if(NOT _alcedo_lensfun_symlink_result EQUAL 0)
                             message(FATAL_ERROR \"Failed to create lensfun soname symlink in \${_frameworks_dir}\")
                         endif()
                        "
                    )
                endif()
            else()
                install(FILES "${_lensfun_soname_path}"
                    DESTINATION "${_bundle_frameworks_dest}"
                    OPTIONAL
                )
            endif()
        endif()

        # Ensure JPEG XL runtime deps are present for OpenImageIO/Homebrew builds.
        set(_jxl_cms_soname_path "")
        foreach(_lib_dir IN LISTS ALCEDO_LIBRARY_HINTS)
            if(EXISTS "${_lib_dir}/libjxl_cms.0.11.dylib")
                set(_jxl_cms_soname_path "${_lib_dir}/libjxl_cms.0.11.dylib")
                break()
            endif()
        endforeach()
        if(_jxl_cms_soname_path)
            file(REAL_PATH "${_jxl_cms_soname_path}" _jxl_cms_real_path)
            if(EXISTS "${_jxl_cms_real_path}")
                install(FILES "${_jxl_cms_real_path}"
                    DESTINATION "${_bundle_frameworks_dest}"
                    OPTIONAL
                )
                get_filename_component(_jxl_cms_real_name "${_jxl_cms_real_path}" NAME)
                if(NOT "${_jxl_cms_real_name}" STREQUAL "libjxl_cms.0.11.dylib")
                    install(CODE
                        "set(_frameworks_dir \"\${CMAKE_INSTALL_PREFIX}/${_bundle_frameworks_dest}\")
                         file(MAKE_DIRECTORY \"\${_frameworks_dir}\")
                         file(REMOVE \"\${_frameworks_dir}/libjxl_cms.0.11.dylib\")
                         execute_process(
                             COMMAND \"${CMAKE_COMMAND}\" -E create_symlink \"${_jxl_cms_real_name}\" \"\${_frameworks_dir}/libjxl_cms.0.11.dylib\"
                             RESULT_VARIABLE _alcedo_jxl_cms_symlink_result
                         )
                         if(NOT _alcedo_jxl_cms_symlink_result EQUAL 0)
                             message(FATAL_ERROR \"Failed to create libjxl_cms soname symlink in \${_frameworks_dir}\")
                         endif()
                        "
                    )
                endif()
            else()
                install(FILES "${_jxl_cms_soname_path}"
                    DESTINATION "${_bundle_frameworks_dest}"
                    OPTIONAL
                )
            endif()
        else()
            message(WARNING "libjxl_cms.0.11.dylib was not found in ALCEDO_LIBRARY_HINTS; app may fail to launch on systems without JPEG XL runtime installed.")
        endif()
    else()
        install(TARGETS ${ALCEDO_MAIN_BIN}
            RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        )

        set(_config_dir "${CMAKE_SOURCE_DIR}/alcedo_studio/src/config")
        install(DIRECTORY "${_config_dir}/fonts/" DESTINATION "${CMAKE_INSTALL_BINDIR}/fonts")
        install(DIRECTORY "${_config_dir}/icc/" DESTINATION "${CMAKE_INSTALL_BINDIR}/config/icc")
        install(DIRECTORY "${_config_dir}/lens_calib/" DESTINATION "${CMAKE_INSTALL_BINDIR}/config/lens_calib")
        install(DIRECTORY "${_config_dir}/nikon_lens/" DESTINATION "${CMAKE_INSTALL_BINDIR}/config/nikon_lens")
        alcedo_install_legal_notices("${CMAKE_INSTALL_BINDIR}")
        alcedo_install_demosaicnet_models("${_config_dir}" "${CMAKE_INSTALL_BINDIR}")
        alcedo_install_film_print_resources("${CMAKE_INSTALL_BINDIR}")

        alcedo_remove_installed_lut_payloads("${CMAKE_INSTALL_BINDIR}/LUTs")
        alcedo_install_opencl_sources("${CMAKE_INSTALL_BINDIR}")
        alcedo_install_vulkan_kernels("${CMAKE_INSTALL_BINDIR}")
        alcedo_install_duckdb_extensions("${CMAKE_INSTALL_BINDIR}")

        if(ALCEDO_BUILD_SEMANTIC_SIDECAR AND ALCEDO_MIND_BINARY)
            install(CODE
                "set(ALCEDO_MIND_BINARY \"${ALCEDO_MIND_BINARY}\")
                 set(ALCEDO_MIND_TARGET_DIR \"${ALCEDO_MIND_TARGET_DIR}\")
                 set(ALCEDO_MIND_DEST_DIR \"\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_BINDIR}\")
                 include(\"${CMAKE_SOURCE_DIR}/scripts/cmake/copy_semantic_sidecar.cmake\")
                "
            )
        endif()

        # ONNX Runtime DirectML of AI Denoise. The application delay-loads onnxruntime.dll.
        # Check the sidecar copy again at install time because it can be rebuilt separately.
        if(ALCEDO_ONNXRUNTIME_DIRECTML_RUNTIME_DLLS)
            string(JOIN "|" _ort_dlls ${ALCEDO_ONNXRUNTIME_DIRECTML_RUNTIME_DLLS})
            set(_sidecar_directml "")
            if(ALCEDO_BUILD_SEMANTIC_SIDECAR AND ALCEDO_MIND_BINARY)
                set(_sidecar_directml "${ALCEDO_MIND_TARGET_DIR}/DirectML.dll")
            endif()
            install(CODE
                "set(ALCEDO_ORT_DLLS \"${_ort_dlls}\")
                 set(ALCEDO_ORT_DEST_DIR \"\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_BINDIR}\")
                 set(ALCEDO_SIDECAR_DIRECTML \"${_sidecar_directml}\")
                 include(\"${ALCEDO_ONNXRUNTIME_DIRECTML_COPY_SCRIPT}\")
                "
            )
        endif()

        if(ALCEDO_ARIA2C_BINARY)
            install(FILES "${ALCEDO_ARIA2C_BINARY}"
                DESTINATION "${CMAKE_INSTALL_BINDIR}"
                PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE
                            GROUP_READ GROUP_EXECUTE
                            WORLD_READ WORLD_EXECUTE
            )
        endif()

        if(APPLE)
            alcedo_install_metal_runtime_libs("${CMAKE_INSTALL_BINDIR}/metallib")
        endif()
        install(TARGETS alcedo_update_installer
            RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        )
        # alcedo-cli sits beside alcedo_main so that `session start` finds it.
        install(TARGETS alcedo_cli
            RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        )
        if(TARGET alcedo_gpu_check)
            install(TARGETS alcedo_gpu_check RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
        endif()
    endif()
endif()

if(WIN32 AND TARGET ${ALCEDO_MAIN_BIN})
    set(CMAKE_INSTALL_SYSTEM_RUNTIME_DESTINATION "${CMAKE_INSTALL_BINDIR}")
    # /openmp makes alcedo_main.exe, EditPipeline.dll and raw_r.dll import vcomp140.dll. The
    # runtime dependency scan drops it because the build PC resolves it from System32, so ship it
    # with the other MSVC runtime DLLs: a PC without the VC++ redistributable cannot start the app.
    set(CMAKE_INSTALL_OPENMP_LIBRARIES TRUE)
    include(InstallRequiredSystemLibraries)

    set(ALCEDO_RUNTIME_DEP_DIRS "" CACHE STRING "Extra directories to search for runtime DLL dependencies during install.")
    set(ALCEDO_RUNTIME_EXES "$<TARGET_FILE:${ALCEDO_MAIN_BIN}>" "$<TARGET_FILE:alcedo_cli>")
    set(ALCEDO_RUNTIME_SEARCH_DIRS "$<TARGET_FILE_DIR:${ALCEDO_MAIN_BIN}>")
    if(TARGET alcedo_gpu_check)
        list(APPEND ALCEDO_RUNTIME_EXES "$<TARGET_FILE:alcedo_gpu_check>")
        list(APPEND ALCEDO_RUNTIME_SEARCH_DIRS "$<TARGET_FILE_DIR:alcedo_gpu_check>")
    endif()
    if(ALCEDO_MIND_BINARY)
        list(APPEND ALCEDO_RUNTIME_EXES "${ALCEDO_MIND_BINARY}")
    endif()
    if(ALCEDO_MIND_TARGET_DIR)
        list(APPEND ALCEDO_RUNTIME_SEARCH_DIRS "${ALCEDO_MIND_TARGET_DIR}")
    endif()

    get_property(_cuda_targets GLOBAL PROPERTY ALCEDO_CUDA_RUNTIME_TARGETS)
    if(_cuda_targets)
        set(_cuda_module_names "")
        foreach(_target IN LISTS _cuda_targets)
            string(APPEND _cuda_module_names "$<TARGET_FILE_NAME:${_target}>\n")
        endforeach()
        file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/cuda-runtime-modules.txt"
            CONTENT "${_cuda_module_names}")
        install(FILES "${CMAKE_BINARY_DIR}/cuda-runtime-modules.txt"
            DESTINATION "${CMAKE_INSTALL_BINDIR}")
    endif()

    set(_third_party_exiv2_bin "${CMAKE_SOURCE_DIR}/alcedo_studio/third_party/exiv2_x64-windows/bin")
    set(_third_party_duckdb_bin "${CMAKE_SOURCE_DIR}/alcedo_studio/third_party/libduckdb-windows")

    set(_vcpkg_bin_dir "")
    if(DEFINED VCPKG_INSTALLED_DIR AND DEFINED VCPKG_TARGET_TRIPLET)
        set(_vcpkg_bin_dir "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/bin")
    endif()

    set(_qt6_bin_dir "")
    get_target_property(_qt6_core_loc Qt6::Core IMPORTED_LOCATION_RELEASE)
    if(NOT _qt6_core_loc)
        get_target_property(_qt6_core_loc Qt6::Core IMPORTED_LOCATION)
    endif()
    if(_qt6_core_loc)
        get_filename_component(_qt6_bin_dir "${_qt6_core_loc}" DIRECTORY)
    endif()

    set(_cuda_bin_dir "")
    if(ALCEDO_CUDA_ENABLED AND CUDAToolkit_BIN_DIR)
        set(_cuda_bin_dir "${CUDAToolkit_BIN_DIR}")
    endif()

    set(_directml_scan_library "")
    set(_directml_exclude_name "")
    if(ALCEDO_ONNXRUNTIME_DIRECTML_RUNTIME_DLLS)
        # The app and sidecar each have a build-side copy. Scan the installed DLL once.
        set(_directml_scan_library "LIBRARIES \"\${_bindir}/DirectML.dll\"")
        set(_directml_exclude_name "\"^directml[.]dll$\"")
    endif()

    install(CODE
        "message(STATUS \"[alcedo] Installing runtime DLL dependencies...\")
         set(_bindir \"\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_BINDIR}\")
         file(MAKE_DIRECTORY \"\${_bindir}\")
         set(_search_dirs
             \"\${_bindir}\"
             ${ALCEDO_RUNTIME_SEARCH_DIRS}
             \"${_third_party_exiv2_bin}\"
             \"${_third_party_duckdb_bin}\"
             \"${_vcpkg_bin_dir}\"
             \"${_qt6_bin_dir}\"
             \"${_cuda_bin_dir}\"
             \${ALCEDO_RUNTIME_DEP_DIRS}
         )
         file(GET_RUNTIME_DEPENDENCIES
             EXECUTABLES ${ALCEDO_RUNTIME_EXES}
             ${_directml_scan_library}
             DIRECTORIES \${_search_dirs}
             RESOLVED_DEPENDENCIES_VAR _resolved
             UNRESOLVED_DEPENDENCIES_VAR _unresolved
             PRE_EXCLUDE_REGEXES
               \"api-ms-win-.*\"
               \"ext-ms-.*\"
               ${_directml_exclude_name}
             POST_EXCLUDE_REGEXES
               \".*[\\\\\\\\/][Ww][Ii][Nn][Dd][Oo][Ww][Ss][\\\\\\\\/].*\"
               \".*[\\\\\\\\/][Ss][Yy][Ss][Tt][Ee][Mm]32[\\\\\\\\/].*\"
               \".*[\\\\\\\\/][Ss][Yy][Ss][Ww][Oo][Ww]64[\\\\\\\\/].*\"
               \"azureattest.*\\\\.dll\"
               \"hvsifiletrust\\\\.dll\"
               \"pdmutilities\\\\.dll\"
               \"wpaxholder\\\\.dll\"
               \"opencv_cudaarithm.*\\\\.dll\"
               \"opencv_cudafilters.*\\\\.dll\"
               \"opencv_cudaimgproc.*\\\\.dll\"
               \"opencv_cudawarping.*\\\\.dll\"
               \"cublasLt64_.*\\\\.dll\"
         )
         list(REMOVE_DUPLICATES _resolved)
         foreach(_dep IN LISTS _resolved)
             file(INSTALL DESTINATION \"\${_bindir}\" TYPE SHARED_LIBRARY FILES \"\${_dep}\")
         endforeach()
         if(NOT \"${_cuda_bin_dir}\" STREQUAL \"\")
             file(GLOB _cuda_runtime_dlls \"${_cuda_bin_dir}/cudart64_*.dll\")
             foreach(_cuda_runtime_dll IN LISTS _cuda_runtime_dlls)
                 file(INSTALL DESTINATION \"\${_bindir}\" TYPE SHARED_LIBRARY FILES \"\${_cuda_runtime_dll}\")
             endforeach()
             if(NOT _cuda_runtime_dlls)
                 message(WARNING \"[alcedo] cudart64_*.dll not found in: ${_cuda_bin_dir}\")
             endif()
         endif()
         if(_unresolved)
             list(JOIN _unresolved \"\\n  \" _unresolved_text)
             message(FATAL_ERROR \"[alcedo] Unresolved runtime deps:\\n  \${_unresolved_text}\")
         endif()
        "
    )

    if(NOT COMMAND qt_generate_deploy_qml_app_script)
        message(FATAL_ERROR "qt_generate_deploy_qml_app_script is unavailable. Use Qt 6.3+ with deployment tooling.")
    endif()

    option(ALCEDO_DEPLOY_SOFTWARE_OPENGL "Bundle opengl32sw.dll for software OpenGL fallback." OFF)

    set(_alcedo_qt_deploy_tool_options_default
        --no-compiler-runtime
        --no-system-d3d-compiler
        --no-system-dxc-compiler
    )
    set(_alcedo_qt_deploy_tool_options_legacy_default
        --no-compiler-runtime
        --no-translations
        --no-system-d3d-compiler
        --no-system-dxc-compiler
    )

    if(NOT DEFINED ALCEDO_QT_DEPLOY_TOOL_OPTIONS OR
       "${ALCEDO_QT_DEPLOY_TOOL_OPTIONS}" STREQUAL "${_alcedo_qt_deploy_tool_options_legacy_default}")
        set(ALCEDO_QT_DEPLOY_TOOL_OPTIONS
            ${_alcedo_qt_deploy_tool_options_default}
            CACHE STRING
            "Semicolon-separated options forwarded to Qt deploy tool during install."
            FORCE
        )
    else()
        set(ALCEDO_QT_DEPLOY_TOOL_OPTIONS
            "${ALCEDO_QT_DEPLOY_TOOL_OPTIONS}"
            CACHE STRING
            "Semicolon-separated options forwarded to Qt deploy tool during install."
        )
    endif()

    set(_deploy_tool_options ${ALCEDO_QT_DEPLOY_TOOL_OPTIONS})
    if(NOT ALCEDO_DEPLOY_SOFTWARE_OPENGL)
        list(APPEND _deploy_tool_options --no-opengl-sw)
    endif()

    qt_generate_deploy_qml_app_script(
        TARGET ${ALCEDO_MAIN_BIN}
        OUTPUT_SCRIPT _alcedo_deploy_script
        NO_UNSUPPORTED_PLATFORM_ERROR
        DEPLOY_TOOL_OPTIONS ${_deploy_tool_options}
    )
    install(SCRIPT ${_alcedo_deploy_script})
endif()

# ── macOS deployment ────────────────────────────────────────────────────────
# Bundles external dylibs + Qt frameworks/plugins/QML modules into
# Alcedo.app so the packaged ZIP/DMG is self-contained.
#
# Build & package workflow:
#   cmake --preset macos_release
#   cmake --build --preset macos_release
#   cmake --build --preset macos_package         # install + create the DMG + ZIP
#
# End-user can run the app from the terminal after mounting/extracting:
#   ./AlcedoStudio.app/Contents/MacOS/AlcedoStudio
# ────────────────────────────────────────────────────────────────────────────
if(APPLE AND ALCEDO_MACOS_BUNDLE AND TARGET ${ALCEDO_MAIN_BIN})

    # Use Qt's QML deploy API (macdeployqt underneath) and pass Homebrew/3rd-party
    # library search roots via -libpath.
    if(NOT COMMAND qt_generate_deploy_qml_app_script)
        message(FATAL_ERROR
            "qt_generate_deploy_qml_app_script is unavailable. "
            "Use Qt 6.3+ with deployment tooling.")
    endif()

    set(_alcedo_macos_deploy_tool_options "")
    if(NOT ALCEDO_MACDEPLOYQT_STRIP)
        list(APPEND _alcedo_macos_deploy_tool_options -no-strip)
    endif()

    set(_alcedo_macos_libpaths "")
    foreach(_lib_dir IN LISTS ALCEDO_LIBRARY_HINTS)
        if(EXISTS "${_lib_dir}")
            list(APPEND _alcedo_macos_libpaths "-libpath=${_lib_dir}")
        endif()
    endforeach()

    if(DEFINED ALCEDO_LENSFUN_LIBRARY_DIR AND NOT "${ALCEDO_LENSFUN_LIBRARY_DIR}" STREQUAL "")
        list(APPEND _alcedo_macos_libpaths "-libpath=${ALCEDO_LENSFUN_LIBRARY_DIR}")
    endif()

    list(REMOVE_DUPLICATES _alcedo_macos_libpaths)
    list(APPEND _alcedo_macos_deploy_tool_options ${_alcedo_macos_libpaths})

    set(_alcedo_macos_deploy_args NO_UNSUPPORTED_PLATFORM_ERROR)
    if(_alcedo_macos_deploy_tool_options)
        list(APPEND _alcedo_macos_deploy_args
            DEPLOY_TOOL_OPTIONS
            ${_alcedo_macos_deploy_tool_options}
        )
    endif()

    qt_generate_deploy_qml_app_script(
        TARGET ${ALCEDO_MAIN_BIN}
        OUTPUT_SCRIPT _alcedo_macos_deploy_script
        ${_alcedo_macos_deploy_args}
    )
    install(SCRIPT ${_alcedo_macos_deploy_script})

    # Build a search-dir list for manual GCC/OpenBLAS runtime fixups.
    set(_alcedo_runtime_dirs ${ALCEDO_LIBRARY_HINTS})
    if(DEFINED ALCEDO_LENSFUN_LIBRARY_DIR AND NOT "${ALCEDO_LENSFUN_LIBRARY_DIR}" STREQUAL "")
        list(APPEND _alcedo_runtime_dirs "${ALCEDO_LENSFUN_LIBRARY_DIR}")
    endif()
    list(REMOVE_DUPLICATES _alcedo_runtime_dirs)
    list(JOIN _alcedo_runtime_dirs ";" _alcedo_runtime_dirs_joined)

    # Qt/macdeployqt already does the main deployment pass.
    # Here we only patch the OpenBLAS -> libgfortran -> libquadmath/libgcc_s chain.
    install(CODE
        "
        set(_alcedo_app_path \"\${CMAKE_INSTALL_PREFIX}/${ALCEDO_MACOS_BUNDLE_NAME}.app\")
        set(_alcedo_fw_dir   \"\${_alcedo_app_path}/Contents/Frameworks\")
        set(_alcedo_search_dirs \"${_alcedo_runtime_dirs_joined}\")

        if(NOT EXISTS \"\${_alcedo_app_path}\")
            message(FATAL_ERROR \"macOS bundle not found: \${_alcedo_app_path}\")
        endif()

        file(MAKE_DIRECTORY \"\${_alcedo_fw_dir}\")

        function(_alcedo_find_lib _out _name)
            set(_found \"\")
            foreach(_dir IN LISTS _alcedo_search_dirs)
                if(EXISTS \"\${_dir}/\${_name}\")
                    set(_found \"\${_dir}/\${_name}\")
                    break()
                endif()
            endforeach()
            set(\${_out} \"\${_found}\" PARENT_SCOPE)
        endfunction()

        function(_alcedo_copy_lib_if_missing _name)
            set(_dst \"\${_alcedo_fw_dir}/\${_name}\")
            if(NOT EXISTS \"\${_dst}\")
                _alcedo_find_lib(_src \"\${_name}\")
                if(\"\${_src}\" STREQUAL \"\")
                    message(FATAL_ERROR \"Required runtime library not found: \${_name}\")
                endif()

                execute_process(
                    COMMAND /bin/cp -fL \"\${_src}\" \"\${_dst}\"
                    RESULT_VARIABLE _copy_result
                )
                if(NOT _copy_result EQUAL 0)
                    message(FATAL_ERROR \"Failed to copy \${_src} -> \${_dst}\")
                endif()
            endif()

            execute_process(COMMAND /bin/chmod u+w \"\${_dst}\" ERROR_QUIET)
        endfunction()

        # Ensure the GCC runtime chain exists in the bundle.
        _alcedo_copy_lib_if_missing(\"libgfortran.5.dylib\")
        _alcedo_copy_lib_if_missing(\"libquadmath.0.dylib\")
        _alcedo_copy_lib_if_missing(\"libgcc_s.1.1.dylib\")

        # Patch libgfortran to use sibling dylibs in Frameworks.
        execute_process(
            COMMAND /usr/bin/install_name_tool
                    -change @rpath/libquadmath.0.dylib @loader_path/libquadmath.0.dylib
                    \"\${_alcedo_fw_dir}/libgfortran.5.dylib\"
            RESULT_VARIABLE _ignore_quadmath
            ERROR_QUIET
        )
        execute_process(
            COMMAND /usr/bin/install_name_tool
                    -change @rpath/libgcc_s.1.1.dylib @loader_path/libgcc_s.1.1.dylib
                    \"\${_alcedo_fw_dir}/libgfortran.5.dylib\"
            RESULT_VARIABLE _ignore_gcc
            ERROR_QUIET
        )

        # Make libopenblas prefer the bundled libgfortran when applicable.
        if(EXISTS \"\${_alcedo_fw_dir}/libopenblas.0.dylib\")
            execute_process(COMMAND /bin/chmod u+w \"\${_alcedo_fw_dir}/libopenblas.0.dylib\" ERROR_QUIET)

            execute_process(
                COMMAND /usr/bin/install_name_tool
                        -change @rpath/libgfortran.5.dylib @loader_path/libgfortran.5.dylib
                        \"\${_alcedo_fw_dir}/libopenblas.0.dylib\"
                RESULT_VARIABLE _ignore_openblas_rpath
                ERROR_QUIET
            )
            execute_process(
                COMMAND /usr/bin/install_name_tool
                        -change @executable_path/../Frameworks/libgfortran.5.dylib @loader_path/libgfortran.5.dylib
                        \"\${_alcedo_fw_dir}/libopenblas.0.dylib\"
                RESULT_VARIABLE _ignore_openblas_exec
                ERROR_QUIET
            )
        endif()

        set(_alcedo_dylib_ids
            \"libopencv_core.412.dylib=@rpath/libopencv_core.412.dylib\"
            \"libopencv_imgproc.412.dylib=@rpath/libopencv_imgproc.412.dylib\"
            \"libopencv_imgcodecs.412.dylib=@rpath/libopencv_imgcodecs.412.dylib\"
            \"libopencv_features2d.412.dylib=@rpath/libopencv_features2d.412.dylib\"
            \"libopencv_flann.412.dylib=@rpath/libopencv_flann.412.dylib\"
            \"libgcc_s.1.1.dylib=@rpath/libgcc_s.1.1.dylib\"
            \"libjxl_cms.0.11.2.dylib=@rpath/libjxl_cms.0.11.dylib\"
        )
        foreach(_alcedo_dylib_id IN LISTS _alcedo_dylib_ids)
            string(REPLACE \"=\" \";\" _alcedo_dylib_id_parts \"\${_alcedo_dylib_id}\")
            list(GET _alcedo_dylib_id_parts 0 _alcedo_dylib_name)
            list(GET _alcedo_dylib_id_parts 1 _alcedo_dylib_install_name)
            set(_alcedo_dylib_path \"\${_alcedo_fw_dir}/\${_alcedo_dylib_name}\")
            if(EXISTS \"\${_alcedo_dylib_path}\")
                execute_process(COMMAND /bin/chmod u+w \"\${_alcedo_dylib_path}\" ERROR_QUIET)
                execute_process(
                    COMMAND /usr/bin/install_name_tool -id \"\${_alcedo_dylib_install_name}\" \"\${_alcedo_dylib_path}\"
                    RESULT_VARIABLE _alcedo_install_id_result
                )
                if(NOT _alcedo_install_id_result EQUAL 0)
                    message(FATAL_ERROR \"Failed to set install name for \${_alcedo_dylib_path}\")
                endif()
            endif()
        endforeach()

        # Optional sanity check for the patched libgfortran.
        execute_process(
            COMMAND /usr/bin/otool -L \"\${_alcedo_fw_dir}/libgfortran.5.dylib\"
            RESULT_VARIABLE _gfortran_otool_result
            OUTPUT_VARIABLE _gfortran_otool_output
            ERROR_VARIABLE  _gfortran_otool_error
        )
        if(NOT _gfortran_otool_result EQUAL 0)
            message(FATAL_ERROR
                \"otool failed for libgfortran.5.dylib: \${_gfortran_otool_error}\")
        endif()

        message(STATUS \"Patched GCC runtime chain for macOS bundle\")
        "
    )

    # alcedo-gpu-check links libraries of Homebrew through the Develop pass of the Vulkan start
    # check (#1302). macdeployqt changes the library paths of the bundle executable only, so this
    # step points the same libraries of the helper at Contents/Frameworks. It runs before the
    # bundle is signed.
    if(TARGET alcedo_gpu_check)
        install(CODE
            "set(ALCEDO_HELPER_EXECUTABLE
                 \"\${CMAKE_INSTALL_PREFIX}/${ALCEDO_MACOS_BUNDLE_NAME}.app/Contents/MacOS/alcedo-gpu-check\")
             set(ALCEDO_FRAMEWORKS_DIR
                 \"\${CMAKE_INSTALL_PREFIX}/${ALCEDO_MACOS_BUNDLE_NAME}.app/Contents/Frameworks\")"
        )
        install(SCRIPT "${CMAKE_SOURCE_DIR}/scripts/cmake/bundle_macos_helper_dependencies.cmake")
    endif()

    if(ALCEDO_MACOS_VERIFY_BUNDLE_DEPS)
        install(CODE
            "set(_alcedo_app_path \"\${CMAKE_INSTALL_PREFIX}/${ALCEDO_MACOS_BUNDLE_NAME}.app\")
             set(_alcedo_fw_dir \"\${_alcedo_app_path}/Contents/Frameworks\")
             set(_alcedo_main_bin \"\${_alcedo_app_path}/Contents/MacOS/${ALCEDO_MACOS_BUNDLE_NAME}\")
             set(_alcedo_mind_bin \"\${_alcedo_app_path}/Contents/MacOS/alcedo_mind\")
             set(_alcedo_aria2c_bin \"\${_alcedo_app_path}/Contents/MacOS/aria2c\")
             set(_alcedo_cli_bin \"\${_alcedo_app_path}/Contents/MacOS/alcedo-cli\")

             if(NOT EXISTS \"\${_alcedo_main_bin}\")
                 message(FATAL_ERROR \"macOS bundle executable not found: \${_alcedo_main_bin}\")
             endif()
             if(NOT EXISTS \"\${_alcedo_cli_bin}\")
                 message(FATAL_ERROR \"alcedo-cli not found in the macOS bundle: \${_alcedo_cli_bin}\")
             endif()

             set(_alcedo_macho_files \"\${_alcedo_main_bin}\" \"\${_alcedo_cli_bin}\")
             if(EXISTS \"\${_alcedo_mind_bin}\")
                 list(APPEND _alcedo_macho_files \"\${_alcedo_mind_bin}\")
             endif()
             if(EXISTS \"\${_alcedo_aria2c_bin}\")
                 list(APPEND _alcedo_macho_files \"\${_alcedo_aria2c_bin}\")
             endif()
             file(GLOB_RECURSE _alcedo_bundle_dylibs
                 \"\${_alcedo_app_path}/Contents/MacOS/*.dylib\"
                 \"\${_alcedo_app_path}/Contents/Resources/duckdb_extensions/*.duckdb_extension\"
                 \"\${_alcedo_app_path}/Contents/Frameworks/*.dylib\"
                 \"\${_alcedo_app_path}/Contents/PlugIns/*.dylib\"
                 \"\${_alcedo_app_path}/Contents/Resources/qml/*.dylib\")
             file(GLOB _alcedo_bundle_framework_dirs
                 LIST_DIRECTORIES true
                 \"\${_alcedo_app_path}/Contents/Frameworks/*.framework\")
             set(_alcedo_bundle_framework_bins \"\")
             foreach(_alcedo_framework_dir IN LISTS _alcedo_bundle_framework_dirs)
                 get_filename_component(_alcedo_framework_name \"\${_alcedo_framework_dir}\" NAME_WE)
                 set(_alcedo_framework_candidates
                     \"\${_alcedo_framework_dir}/\${_alcedo_framework_name}\"
                     \"\${_alcedo_framework_dir}/Versions/Current/\${_alcedo_framework_name}\")
                 file(GLOB _alcedo_versioned_framework_bins
                     \"\${_alcedo_framework_dir}/Versions/*/\${_alcedo_framework_name}\")
                 list(APPEND _alcedo_framework_candidates
                     \${_alcedo_versioned_framework_bins})
                 foreach(_alcedo_framework_candidate IN LISTS _alcedo_framework_candidates)
                     if(EXISTS \"\${_alcedo_framework_candidate}\" AND
                        NOT IS_DIRECTORY \"\${_alcedo_framework_candidate}\")
                         list(APPEND _alcedo_bundle_framework_bins
                             \"\${_alcedo_framework_candidate}\")
                     endif()
                 endforeach()
             endforeach()
             list(APPEND _alcedo_macho_files
                 \${_alcedo_bundle_dylibs}
                 \${_alcedo_bundle_framework_bins})
             set(_alcedo_resolved_macho_files \"\")
             foreach(_alcedo_macho_file IN LISTS _alcedo_macho_files)
                 if(EXISTS \"\${_alcedo_macho_file}\")
                     get_filename_component(_alcedo_resolved_macho_file
                         \"\${_alcedo_macho_file}\" REALPATH)
                     list(APPEND _alcedo_resolved_macho_files
                         \"\${_alcedo_resolved_macho_file}\")
                 endif()
             endforeach()
             set(_alcedo_macho_files \${_alcedo_resolved_macho_files})
             list(REMOVE_DUPLICATES _alcedo_macho_files)

             set(_alcedo_bad_deps \"\")
             set(_alcedo_missing_rpath_deps \"\")
             set(_alcedo_missing_relative_deps \"\")

             function(_alcedo_verify_dependency _owner _dep)
                 if(\"\${_dep}\" MATCHES \"^/System/Library/\" OR
                    \"\${_dep}\" MATCHES \"^/usr/lib/\")
                     return()
                 endif()

                 if(\"\${_dep}\" MATCHES \"^@rpath/(.+)$\")
                     set(_rel \"\${CMAKE_MATCH_1}\")
                     get_filename_component(_owner_name \"\${_owner}\" NAME)
                     get_filename_component(_dep_name \"\${_rel}\" NAME)
                     if(\"\${_owner_name}\" STREQUAL \"\${_dep_name}\")
                         return()
                     endif()
                     if(EXISTS \"\${_alcedo_fw_dir}/\${_rel}\")
                         return()
                     endif()
                     if(EXISTS \"\${_alcedo_app_path}/Contents/MacOS/\${_rel}\")
                         return()
                     endif()
                     if(\"\${_rel}\" MATCHES \"^libswift.*\\\\.dylib$\")
                         execute_process(
                             COMMAND /usr/bin/otool -l \"\${_owner}\"
                             RESULT_VARIABLE _alcedo_owner_rpath_result
                             OUTPUT_VARIABLE _alcedo_owner_rpath_output
                             ERROR_QUIET)
                         if(_alcedo_owner_rpath_result EQUAL 0 AND
                            _alcedo_owner_rpath_output MATCHES \"path /usr/lib/swift \\\\(offset\")
                             return()
                         endif()
                     endif()
                     list(APPEND _alcedo_missing_rpath_deps
                         \"\${_owner} -> \${_dep}\")
                     set(_alcedo_missing_rpath_deps \"\${_alcedo_missing_rpath_deps}\" PARENT_SCOPE)
                     return()
                 endif()

                 if(\"\${_dep}\" MATCHES \"^@executable_path/(.+)$\")
                     set(_rel \"\${CMAKE_MATCH_1}\")
                     if(EXISTS \"\${_alcedo_app_path}/Contents/MacOS/\${_rel}\")
                         return()
                     endif()
                     list(APPEND _alcedo_missing_relative_deps
                         \"\${_owner} -> \${_dep}\")
                     set(_alcedo_missing_relative_deps \"\${_alcedo_missing_relative_deps}\" PARENT_SCOPE)
                     return()
                 endif()

                 if(\"\${_dep}\" MATCHES \"^@loader_path/(.+)$\")
                     set(_rel \"\${CMAKE_MATCH_1}\")
                     get_filename_component(_owner_dir \"\${_owner}\" DIRECTORY)
                     if(EXISTS \"\${_owner_dir}/\${_rel}\")
                         return()
                     endif()
                     list(APPEND _alcedo_missing_relative_deps
                         \"\${_owner} -> \${_dep}\")
                     set(_alcedo_missing_relative_deps \"\${_alcedo_missing_relative_deps}\" PARENT_SCOPE)
                     return()
                 endif()

                 if(\"\${_dep}\" MATCHES \"^/\")
                     list(APPEND _alcedo_bad_deps \"\${_owner} -> \${_dep}\")
                     set(_alcedo_bad_deps \"\${_alcedo_bad_deps}\" PARENT_SCOPE)
                 endif()
             endfunction()

             foreach(_alcedo_macho IN LISTS _alcedo_macho_files)
                 if(IS_DIRECTORY \"\${_alcedo_macho}\")
                     continue()
                 endif()
                 execute_process(
                     COMMAND /usr/bin/otool -L \"\${_alcedo_macho}\"
                     RESULT_VARIABLE _alcedo_otool_result
                     OUTPUT_VARIABLE _alcedo_otool_output
                     ERROR_QUIET)
                 if(NOT _alcedo_otool_result EQUAL 0)
                     continue()
                 endif()

                 string(REPLACE \"\\n\" \";\" _alcedo_otool_lines \"\${_alcedo_otool_output}\")
                 foreach(_alcedo_otool_line IN LISTS _alcedo_otool_lines)
                     string(STRIP \"\${_alcedo_otool_line}\" _alcedo_otool_line)
                     if(\"\${_alcedo_otool_line}\" STREQUAL \"\" OR
                        \"\${_alcedo_otool_line}\" MATCHES \":$\")
                         continue()
                     endif()
                     string(REGEX MATCH \"^[^ ]+\" _alcedo_dep \"\${_alcedo_otool_line}\")
                     _alcedo_verify_dependency(\"\${_alcedo_macho}\" \"\${_alcedo_dep}\")
                 endforeach()
             endforeach()

             if(_alcedo_bad_deps)
                 list(JOIN _alcedo_bad_deps \"\\n  \" _alcedo_bad_deps_text)
                 message(FATAL_ERROR
                     \"macOS bundle contains dependencies outside the app/system roots:\\n  \${_alcedo_bad_deps_text}\")
             endif()

             if(_alcedo_missing_rpath_deps)
                 list(JOIN _alcedo_missing_rpath_deps \"\\n  \" _alcedo_missing_rpath_deps_text)
                 message(FATAL_ERROR
                     \"macOS bundle contains @rpath dependencies that are not present in Contents/Frameworks:\\n  \${_alcedo_missing_rpath_deps_text}\")
             endif()

             if(_alcedo_missing_relative_deps)
                 list(JOIN _alcedo_missing_relative_deps \"\\n  \" _alcedo_missing_relative_deps_text)
                 message(FATAL_ERROR
                     \"macOS bundle contains @loader_path/@executable_path dependencies that cannot be resolved:\\n  \${_alcedo_missing_relative_deps_text}\")
             endif()

             message(STATUS \"Verified macOS bundle runtime dependencies\")
            "
        )
    endif()

    # The install copies the build-tree bundle as a whole. A run from the build tree leaves the
    # sidecar log directory next to alcedo_mind; it must not reach the packages.
    install(CODE
        "set(_alcedo_build_log_dir \"\${CMAKE_INSTALL_PREFIX}/${ALCEDO_MACOS_BUNDLE_NAME}.app/Contents/MacOS/log\")
         if(EXISTS \"\${_alcedo_build_log_dir}\")
             message(STATUS \"Removing build-tree log directory from bundle: \${_alcedo_build_log_dir}\")
             file(REMOVE_RECURSE \"\${_alcedo_build_log_dir}\")
         endif()
        "
    )

    # Sign only after all bundle mutations are complete.
    if(NOT "${ALCEDO_MACOS_CODESIGN_IDENTITY}" STREQUAL "")
        install(CODE
            "set(_alcedo_app_path \"\${CMAKE_INSTALL_PREFIX}/${ALCEDO_MACOS_BUNDLE_NAME}.app\")
             if(EXISTS \"\${_alcedo_app_path}\")
                 if(EXISTS \"/usr/bin/codesign\")
                     set(_alcedo_codesign_options \"${ALCEDO_MACOS_CODESIGN_OPTIONS}\")
                     if(${ALCEDO_MACOS_CODESIGN_TIMESTAMP})
                         set(_alcedo_codesign_timestamp --timestamp)
                     else()
                         set(_alcedo_codesign_timestamp --timestamp=none)
                     endif()
                     execute_process(
                         COMMAND /usr/bin/codesign
                                 --force
                                 --deep
                                 \${_alcedo_codesign_options}
                                 --sign \"${ALCEDO_MACOS_CODESIGN_IDENTITY}\"
                                 \${_alcedo_codesign_timestamp}
                                 \"\${_alcedo_app_path}\"
                         RESULT_VARIABLE _alcedo_codesign_result
                     )
                     if(NOT _alcedo_codesign_result EQUAL 0)
                         message(FATAL_ERROR
                             \"codesign failed for \${_alcedo_app_path} (exit=\${_alcedo_codesign_result})\")
                     endif()
                 else()
                     message(WARNING \"/usr/bin/codesign not found; skipping macOS bundle re-sign\")
                 endif()
             else()
                 message(WARNING \"macOS bundle not found for re-sign: \${_alcedo_app_path}\")
             endif()
            "
        )
    endif()
endif()


file(GLOB_RECURSE ALL_SOURCE_FILES
    "${CMAKE_SOURCE_DIR}/alcedo_studio/src/*.c"
    "${CMAKE_SOURCE_DIR}/alcedo_studio/src/*.cpp"
    "${CMAKE_SOURCE_DIR}/alcedo_studio/src/*.cu"
    "${CMAKE_SOURCE_DIR}/alcedo_studio/src/*.h"
    "${CMAKE_SOURCE_DIR}/alcedo_studio/src/*.hpp"
    "${CMAKE_SOURCE_DIR}/alcedo_studio/src/*.cuh")

# Files compiled by clang-tidy; keep to TUs so compile_commands entries are used.
file(GLOB_RECURSE TIDY_SOURCE_FILES
    "${CMAKE_SOURCE_DIR}/alcedo_studio/src/*.c"
    "${CMAKE_SOURCE_DIR}/alcedo_studio/src/*.cpp"
    "${CMAKE_SOURCE_DIR}/alcedo_studio/src/*.cu"
    "${CMAKE_SOURCE_DIR}/alcedo_studio/tests/*.cpp")

# Header filter: allow both '/' and '\\' so Windows paths match.
set(MY_HEADER_FILTER ".*alcedo[\\\\/](src|tests)[\\\\/].*")

add_custom_target(format
    COMMAND clang-format
    -i
    -style=file
    ${ALL_SOURCE_FILES}
    COMMENT "Running clang-format on source files"
)

add_custom_target(tidy
    COMMAND clang-tidy
    "\"-p=${CMAKE_BINARY_DIR}\""
    "\"--config-file=${CMAKE_SOURCE_DIR}/.clang-tidy\""
    "\"--header-filter=${MY_HEADER_FILTER}\""
    "\"--extra-arg=--driver-mode=cl\""
    "\"--extra-arg=-fms-compatibility\""
    "\"--extra-arg=-fms-extensions\""
    "-fix"
    "-fix-errors"
    ${TIDY_SOURCE_FILES}
    COMMENT "Running clang-tidy on source files"
)

set(CPACK_PACKAGE_NAME "alcedo")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_FILE_NAME "${CPACK_PACKAGE_NAME}-${CPACK_PACKAGE_VERSION}-${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}")
if(APPLE AND ALCEDO_MACOS_BUNDLE)
    # The update ZIP is created from the same bundle by create_macos_update_zip.cmake.
    set(CPACK_GENERATOR "DragNDrop")
    set(CPACK_PACKAGE_NAME "${ALCEDO_MACOS_BUNDLE_NAME}")
    set(CPACK_PACKAGE_FILE_NAME "${CPACK_PACKAGE_NAME}-${CPACK_PACKAGE_VERSION}-${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}")
    set(CPACK_DMG_VOLUME_NAME "${ALCEDO_MACOS_BUNDLE_NAME}")
    set(CPACK_DMG_FORMAT "UDBZ")
    # Package / DMG volume icon (same brand mark as the .app bundle).
    set(_alcedo_macos_pkg_icns
        "${CMAKE_SOURCE_DIR}/alcedo_studio/src/config/ICON/alcedo_icon.icns")
    if(EXISTS "${_alcedo_macos_pkg_icns}")
        set(CPACK_PACKAGE_ICON "${_alcedo_macos_pkg_icns}")
    endif()
elseif(WIN32 AND TARGET ${ALCEDO_MAIN_BIN})
    # ------------------------------------------------------------------
    # Windows installer packaging (WIX and/or NSIS)
    # ------------------------------------------------------------------
    set(CPACK_PACKAGE_NAME "Alcedo Studio")
    set(CPACK_PACKAGE_VENDOR "Alcedo Studio")
    set(CPACK_PACKAGE_INSTALL_DIRECTORY "Alcedo Studio")
    set(CPACK_PACKAGE_FILE_NAME "AlcedoStudio-${PROJECT_VERSION}-Windows-${CMAKE_SYSTEM_PROCESSOR}")
    set(CPACK_PACKAGE_DESCRIPTION_SUMMARY
        "Alcedo Studio — RAW photo editor and digital asset manager")
    set(CPACK_PACKAGE_DESCRIPTION
        "Alcedo Studio is a RAW photo editor and digital asset management (DAM) application with GPU-accelerated processing, versioned edits, and a DuckDB-backed library. Development after v0.1.1 is licensed under GPL-3.0-only; see the included license agreement for details.")
    set(CPACK_PACKAGE_HOMEPAGE_URL "https://alcedo.studio")
    set(CPACK_PACKAGE_CONTACT "https://github.com/zidage/AlcedoStudio")

    set(_pkg_res_dir "${CMAKE_SOURCE_DIR}/packaging/windows")
    if(EXISTS "${_pkg_res_dir}/EULA_RTF.rtf")
        set(CPACK_RESOURCE_FILE_LICENSE "${_pkg_res_dir}/EULA_RTF.rtf")
    endif()
    if(EXISTS "${_pkg_res_dir}/alcedo.ico")
        set(CPACK_NSIS_MUI_ICON "${_pkg_res_dir}/alcedo.ico")
        set(CPACK_NSIS_MUI_UNIICON "${_pkg_res_dir}/alcedo.ico")
        set(CPACK_WIX_PRODUCT_ICON "${_pkg_res_dir}/alcedo.ico")
    endif()

    # --- NSIS settings ------------------------------------------------
    set(CPACK_NSIS_DISPLAY_NAME "Alcedo Studio ${PROJECT_VERSION}")
    set(CPACK_NSIS_PACKAGE_NAME "Alcedo Studio")
    set(CPACK_NSIS_INSTALLED_ICON_NAME "bin\\\\alcedo_main.exe")
    set(CPACK_NSIS_HELP_LINK "https://alcedo.studio")
    set(CPACK_NSIS_URL_INFO_ABOUT "https://alcedo.studio")
    set(CPACK_NSIS_CONTACT "https://github.com/zidage/AlcedoStudio")
    set(CPACK_NSIS_ENABLE_UNINSTALL_BEFORE_INSTALL ON)
    set(CPACK_NSIS_MODIFY_PATH OFF)
    set(CPACK_NSIS_MUI_FINISHPAGE_RUN "alcedo_main.exe")
    set(CPACK_NSIS_EXECUTABLES_DIRECTORY "bin")
    # CPack already derives the previous installation root from its registered
    # UninstallString into $3 before silently uninstalling an older build. Old
    # updater helpers only pass /S, so inherit that root when no explicit /D
    # override was supplied. New helpers pass /D and therefore keep priority.
    string(CONCAT CPACK_NSIS_EXTRA_PREINSTALL_COMMANDS
        "StrCmp \\\"$IS_DEFAULT_INSTALLDIR\\\" \\\"1\\\" 0 alcedo_install_path_ready\n"
        "StrCmp \\\"$3\\\" \\\"\\\" alcedo_install_path_ready\n"
        "StrCpy $INSTDIR \\\"$3\\\"\n"
        "SetOutPath \\\"$INSTDIR\\\"\n"
        "alcedo_install_path_ready:\n"
    )
    set(CPACK_NSIS_MENU_LINKS
        "https://alcedo.studio" "Alcedo Studio Website"
        "https://zidage.github.io/AlcedoStudio_docs/" "Documentation"
    )

    # Start-menu shortcut. Point the icon at the uniquely named sidecar so
    # Explorer does not keep a cached OR/bird tile after an in-place upgrade
    # to the same alcedo_main.exe path.
    set(CPACK_NSIS_CREATE_ICONS_EXTRA
        "CreateShortCut \\\"$SMPROGRAMS\\\\$STARTMENU_FOLDER\\\\Alcedo Studio.lnk\\\" \\\"$INSTDIR\\\\bin\\\\alcedo_main.exe\\\" \\\"\\\" \\\"$INSTDIR\\\\bin\\\\alcedo_studio_ao.ico\\\" 0"
    )
    set(CPACK_NSIS_DELETE_ICONS_EXTRA
        "Delete \\\"$SMPROGRAMS\\\\$STARTMENU_FOLDER\\\\Alcedo Studio.lnk\\\""
    )
    # Desktop shortcut, then ask the shell to refresh cached icons.
    string(CONCAT CPACK_NSIS_EXTRA_INSTALL_COMMANDS
        "CreateShortCut \\\"$DESKTOP\\\\Alcedo Studio.lnk\\\" \\\"$INSTDIR\\\\bin\\\\alcedo_main.exe\\\" \\\"\\\" \\\"$INSTDIR\\\\bin\\\\alcedo_studio_ao.ico\\\" 0\n"
        "System::Call 'shell32::SHChangeNotify(i 0x08000000, i 0, i 0, i 0)'\n"
    )
    set(CPACK_NSIS_EXTRA_UNINSTALL_COMMANDS
        "Delete \\\"$DESKTOP\\\\Alcedo Studio.lnk\\\""
    )

    # --- WiX settings -------------------------------------------------
    set(CPACK_WIX_PROGRAM_MENU_FOLDER "Alcedo Studio")
    set(CPACK_WIX_CULTURES "zh-CN;en-US")
    set(CPACK_WIX_PROPERTY_ARPURLINFOABOUT "https://alcedo.studio")
    set(CPACK_WIX_PROPERTY_ARPHELPLINK "https://zidage.github.io/AlcedoStudio_docs/")
    set(CPACK_WIX_PROPERTY_ARPCOMMENTS
        "RAW photo editor and digital asset manager")
    # Fixed upgrade GUID so subsequent installers replace the same product.
    set(CPACK_WIX_UPGRADE_GUID "0EF54FAE-B541-4077-BB2A-7EDB85133B8E")

    # Auto-detect installer generators. Windows update packages are installers;
    # portable ZIP archives are not produced.
    set(_alcedo_win_generators "")
    find_program(_ALCEDO_WIX_CANDLE candle.exe
        PATHS
            "$ENV{WIX}bin"
            "C:/Program Files (x86)/WiX Toolset v3.11/bin"
            "C:/Program Files/WiX Toolset v3.11/bin"
            "C:/Program Files (x86)/WiX Toolset v3.14/bin"
            "C:/Program Files/WiX Toolset v3.14/bin"
    )
    find_program(_ALCEDO_WIX_LIGHT light.exe
        PATHS
            "$ENV{WIX}bin"
            "C:/Program Files (x86)/WiX Toolset v3.11/bin"
            "C:/Program Files/WiX Toolset v3.11/bin"
            "C:/Program Files (x86)/WiX Toolset v3.14/bin"
            "C:/Program Files/WiX Toolset v3.14/bin"
    )
    if(_ALCEDO_WIX_CANDLE AND _ALCEDO_WIX_LIGHT)
        list(APPEND _alcedo_win_generators "WIX")
    endif()
    find_program(_ALCEDO_NSIS_MAKENSIS makensis.exe)
    if(_ALCEDO_NSIS_MAKENSIS)
        list(APPEND _alcedo_win_generators "NSIS")
    endif()
    if(NOT _ALCEDO_NSIS_MAKENSIS)
        message(FATAL_ERROR
            "Windows packaging requires NSIS for the automatic-update EXE; ZIP fallback packages are disabled.")
    endif()

    set(CPACK_GENERATOR "${_alcedo_win_generators}")
    message(STATUS "[alcedo] Windows package generators: ${CPACK_GENERATOR}")
else()
    set(CPACK_GENERATOR "ZIP")
endif()
# Package only the application install component. Bundled gRPC/RE2 development files are
# installed under AlcedoGrpcDevelopment (see alcedo_studio/src/third_party/CMakeLists.txt).
set(ALCEDO_PACKAGE_INSTALL_COMPONENT "Unspecified")
set(CPACK_INSTALL_CMAKE_PROJECTS
    "${CMAKE_BINARY_DIR};${CMAKE_PROJECT_NAME};${ALCEDO_PACKAGE_INSTALL_COMPONENT};/")
if(APPLE AND ALCEDO_MACOS_BUNDLE AND TARGET ${ALCEDO_MAIN_BIN})
    # Package the .app that `cmake --install` already deployed, signed, and verified. Running
    # the install rules again would repeat macdeployqt and signing for each CPack generator,
    # and the packages would not be the verified bundle.
    set(CPACK_ALCEDO_MACOS_APP "${CMAKE_INSTALL_PREFIX}/${ALCEDO_MACOS_BUNDLE_NAME}.app")
    set(CPACK_INSTALL_CMAKE_PROJECTS "")
    set(CPACK_INSTALLED_DIRECTORIES "${CPACK_ALCEDO_MACOS_APP};${ALCEDO_MACOS_BUNDLE_NAME}.app")
    set(CPACK_POST_BUILD_SCRIPTS "${CMAKE_SOURCE_DIR}/scripts/cmake/create_macos_update_zip.cmake")
endif()
include(CPack)

if(APPLE AND ALCEDO_MACOS_BUNDLE AND TARGET ${ALCEDO_MAIN_BIN})
    add_custom_target(macos_package
        COMMAND "${CMAKE_COMMAND}" -E rm -rf
                "${CMAKE_INSTALL_PREFIX}/${ALCEDO_MACOS_BUNDLE_NAME}.app"
        COMMAND "${CMAKE_COMMAND}" --install "${CMAKE_BINARY_DIR}"
                --component "${ALCEDO_PACKAGE_INSTALL_COMPONENT}"
        COMMAND "${CMAKE_SOURCE_DIR}/scripts/verify_macos_install_tree.sh"
                --install-dir "${CMAKE_INSTALL_PREFIX}"
                --bundle-name "${ALCEDO_MACOS_BUNDLE_NAME}"
                --require-film-print-resources
        COMMAND "${CMAKE_CPACK_COMMAND}" --config "${CMAKE_BINARY_DIR}/CPackConfig.cmake" -B "${CMAKE_INSTALL_PREFIX}"
        DEPENDS ${ALCEDO_MAIN_BIN}
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
        COMMENT "Installing ${ALCEDO_MACOS_BUNDLE_NAME}.app and creating macOS packages"
        USES_TERMINAL
    )
    if(TARGET alcedo_gpu_check)
        add_dependencies(macos_package alcedo_gpu_check)
    endif()
endif()

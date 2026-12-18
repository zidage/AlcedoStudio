# Slang kernel build rule of the Vulkan backend (#1036, plan section 4.3).
#
# Usage:
#   alcedo_find_slang_tools()
#   alcedo_add_slang_kernels(<target>
#       GROUP <group>
#       SOURCE <file.slang>
#       KERNELS <kernel>...
#       [INCLUDE_DIRS <dir>...]
#       [OUTPUT_DIR <dir>])
#
# alcedo_add_slang_kernels compiles each kernel of one group to its own SPIR-V module with one entry
# point (the entry point name is the kernel name), validates each module with spirv-val, checks it
# with the vendor compiler linter scripts/vulkan/spirv_vendor_lint.py, and writes
# <OUTPUT_DIR>/<kernel>.spv for each kernel and the kernel inventory <OUTPUT_DIR>/<group>.kernels.
# Each line of the inventory is "<kernel><TAB><kernel>.spv<TAB><SHA-256 of the module>".
# VulkanShaderModuleRegistry reads the inventory. A slangc or spirv-val error or a linter finding
# stops the build; slangc reports the error with the file and the line.
#
# The linter finds valid SPIR-V forms that a vendor Vulkan compiler miscompiles (#1593): its rule
# table has the form, the safe form, the driver, and the record of each one.
#
# A module has one entry point because of #1519: the AMD Legacy driver (RDNA1, RDNA2) compiled
# camera_color_acescc in a module with two entry points to a load from address zero, and to the
# correct address in a module of its own. The kernels of a group share their Slang source only.
#
# <target> is a custom target that collects the kernel groups. The function adds the custom target
# <target>_<group> and makes <target> depend on it. The default OUTPUT_DIR is
# ALCEDO_VULKAN_KERNEL_BUILD_ROOT. A group in that folder adds its modules and its inventory to the
# global property ALCEDO_VULKAN_KERNEL_FILES, the file list of the installed kernel folder
# (alcedo_install_vulkan_kernels in the root CMakeLists.txt).

set(_ALCEDO_SLANG_KERNELS_DIR "${CMAKE_CURRENT_LIST_DIR}")
get_filename_component(_ALCEDO_SPIRV_VENDOR_LINT
    "${CMAKE_CURRENT_LIST_DIR}/../../../scripts/vulkan/spirv_vendor_lint.py" ABSOLUTE)

# Finds slangc and spirv-val of the Vulkan SDK (VX1: slangc 2025.17.2) and the Python 3 interpreter of
# the vendor compiler linter. Stops the configure when one is absent.
function(alcedo_find_slang_tools)
    set(_hints "")
    if(DEFINED ENV{VULKAN_SDK})
        file(TO_CMAKE_PATH "$ENV{VULKAN_SDK}" _sdk)
        list(APPEND _hints "${_sdk}/Bin" "${_sdk}/bin")
    endif()
    find_program(ALCEDO_SLANGC_EXECUTABLE NAMES slangc HINTS ${_hints}
        DOC "slangc of the Vulkan SDK (Slang to SPIR-V)")
    find_program(ALCEDO_SPIRV_VAL_EXECUTABLE NAMES spirv-val HINTS ${_hints}
        DOC "spirv-val of the Vulkan SDK")
    if(NOT ALCEDO_SLANGC_EXECUTABLE OR NOT ALCEDO_SPIRV_VAL_EXECUTABLE)
        message(FATAL_ERROR
            "[alcedo] ALCEDO_ENABLE_VULKAN needs slangc and spirv-val. Install the Vulkan SDK "
            "and set VULKAN_SDK, or set ALCEDO_SLANGC_EXECUTABLE and ALCEDO_SPIRV_VAL_EXECUTABLE. "
            "slangc: '${ALCEDO_SLANGC_EXECUTABLE}', spirv-val: '${ALCEDO_SPIRV_VAL_EXECUTABLE}'.")
    endif()
    execute_process(COMMAND "${ALCEDO_SLANGC_EXECUTABLE}" -v
        OUTPUT_VARIABLE _version ERROR_VARIABLE _version_error
        OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_STRIP_TRAILING_WHITESPACE)
    message(STATUS "[alcedo] slangc ${_version}${_version_error}: ${ALCEDO_SLANGC_EXECUTABLE}")

    find_package(Python3 COMPONENTS Interpreter)
    if(NOT Python3_Interpreter_FOUND)
        message(FATAL_ERROR
            "[alcedo] ALCEDO_ENABLE_VULKAN needs Python 3 for the kernel linter "
            "scripts/vulkan/spirv_vendor_lint.py. Install Python 3, or set Python3_EXECUTABLE.")
    endif()
    set(ALCEDO_SPIRV_LINT_PYTHON "${Python3_EXECUTABLE}" CACHE INTERNAL
        "Python 3 interpreter of the Vulkan kernel linter")
endfunction()

function(alcedo_add_slang_kernels target)
    cmake_parse_arguments(ARG "" "GROUP;SOURCE;OUTPUT_DIR" "KERNELS;INCLUDE_DIRS" ${ARGN})
    if(NOT ARG_GROUP OR NOT ARG_SOURCE OR NOT ARG_KERNELS)
        message(FATAL_ERROR "alcedo_add_slang_kernels(${target}): GROUP, SOURCE, and KERNELS are required.")
    endif()
    if(ARG_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "alcedo_add_slang_kernels(${target}): unknown arguments ${ARG_UNPARSED_ARGUMENTS}.")
    endif()
    if(NOT ALCEDO_SLANGC_EXECUTABLE OR NOT ALCEDO_SPIRV_VAL_EXECUTABLE OR NOT ALCEDO_SPIRV_LINT_PYTHON)
        message(FATAL_ERROR "alcedo_add_slang_kernels(${target}): call alcedo_find_slang_tools() first.")
    endif()
    if(NOT ARG_GROUP MATCHES "^[A-Za-z0-9_]+$")
        message(FATAL_ERROR "alcedo_add_slang_kernels(${target}): group '${ARG_GROUP}' must be a C identifier.")
    endif()
    foreach(_kernel IN LISTS ARG_KERNELS)
        if(NOT _kernel MATCHES "^[A-Za-z_][A-Za-z0-9_]*$")
            message(FATAL_ERROR "alcedo_add_slang_kernels(${target}): kernel '${_kernel}' must be a C identifier.")
        endif()
    endforeach()

    set(_output_dir "${ARG_OUTPUT_DIR}")
    if(NOT _output_dir)
        set(_output_dir "${ALCEDO_VULKAN_KERNEL_BUILD_ROOT}")
    endif()
    if(NOT _output_dir)
        message(FATAL_ERROR "alcedo_add_slang_kernels(${target}): no OUTPUT_DIR and no ALCEDO_VULKAN_KERNEL_BUILD_ROOT.")
    endif()
    get_filename_component(_source "${ARG_SOURCE}" ABSOLUTE)

    # slangc writes into an intermediate folder. A module goes to the output folder only after
    # spirv-val and the linter accept it, so an invalid module never reaches the kernel folder.
    set(_work_dir "${CMAKE_CURRENT_BINARY_DIR}/slang_kernels/${ARG_GROUP}")
    set(_inventory "${_output_dir}/${ARG_GROUP}.kernels")

    set(_include_args "")
    foreach(_dir IN LISTS ARG_INCLUDE_DIRS)
        list(APPEND _include_args -I "${_dir}")
    endforeach()
    string(REPLACE ";" "," _kernel_list "${ARG_KERNELS}")

    # Plan section 4.3 (VX1): SPIR-V 1.6, scalar layout, the kernel name as the entry point name.
    # One slangc run for each kernel: one entry point in each module (#1519).
    set(_modules "")
    foreach(_kernel IN LISTS ARG_KERNELS)
        set(_work_module "${_work_dir}/${_kernel}.spv")
        set(_depfile "${_work_dir}/${_kernel}.d")
        set(_module "${_output_dir}/${_kernel}.spv")
        add_custom_command(
            # The module is the first output: ninja expects the depfile to name it, and the copy
            # script rewrites the slangc depfile to name it.
            OUTPUT "${_module}" "${_work_module}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${_work_dir}" "${_output_dir}"
            COMMAND "${ALCEDO_SLANGC_EXECUTABLE}" "${_source}"
                    -target spirv -profile spirv_1_6 -fvk-use-scalar-layout -fvk-use-entrypoint-name
                    -O2 ${_include_args} -entry "${_kernel}"
                    -o "${_work_module}" -depfile "${_depfile}"
            COMMAND "${ALCEDO_SPIRV_VAL_EXECUTABLE}" --target-env vulkan1.3 --scalar-block-layout
                    "${_work_module}"
            COMMAND "${ALCEDO_SPIRV_LINT_PYTHON}" "${_ALCEDO_SPIRV_VENDOR_LINT}" --quiet "${_work_module}"
            COMMAND "${CMAKE_COMMAND}"
                    "-DALCEDO_SLANG_MODULE=${_work_module}"
                    "-DALCEDO_SLANG_OUTPUT_MODULE=${_module}"
                    "-DALCEDO_SLANG_DEPFILE=${_depfile}"
                    -P "${_ALCEDO_SLANG_KERNELS_DIR}/copy_slang_kernel_module.cmake"
            DEPENDS "${_source}" "${_ALCEDO_SLANG_KERNELS_DIR}/copy_slang_kernel_module.cmake"
                    "${_ALCEDO_SPIRV_VENDOR_LINT}"
            DEPFILE "${_depfile}"
            COMMENT "slangc ${ARG_GROUP}: ${_kernel}"
            VERBATIM)
        list(APPEND _modules "${_module}")
    endforeach()

    add_custom_command(
        OUTPUT "${_inventory}"
        COMMAND "${CMAKE_COMMAND}"
                "-DALCEDO_SLANG_GROUP=${ARG_GROUP}"
                "-DALCEDO_SLANG_KERNELS=${_kernel_list}"
                "-DALCEDO_SLANG_OUTPUT_DIR=${_output_dir}"
                -P "${_ALCEDO_SLANG_KERNELS_DIR}/write_slang_kernel_inventory.cmake"
        DEPENDS ${_modules} "${_ALCEDO_SLANG_KERNELS_DIR}/write_slang_kernel_inventory.cmake"
        COMMENT "kernel inventory ${ARG_GROUP}"
        VERBATIM)

    if(ALCEDO_VULKAN_KERNEL_BUILD_ROOT AND _output_dir STREQUAL ALCEDO_VULKAN_KERNEL_BUILD_ROOT)
        set_property(GLOBAL APPEND PROPERTY ALCEDO_VULKAN_KERNEL_FILES ${_modules} "${_inventory}")
    endif()

    set(_group_target "${target}_${ARG_GROUP}")
    add_custom_target(${_group_target} DEPENDS ${_modules} "${_inventory}" SOURCES "${_source}")
    if(NOT TARGET ${target})
        add_custom_target(${target})
    endif()
    add_dependencies(${target} ${_group_target})
endfunction()

# Script step of alcedo_add_slang_kernels (AlcedoSlangKernels.cmake): copies the module that
# spirv-val accepted into the kernel folder and writes the kernel inventory of its group.
#
# Inputs: ALCEDO_SLANG_MODULE (validated module), ALCEDO_SLANG_GROUP, ALCEDO_SLANG_KERNELS
# (comma-separated kernel names), ALCEDO_SLANG_OUTPUT_DIR, and optionally ALCEDO_SLANG_DEPFILE
# (the slangc depfile, whose target is rewritten to the module in the kernel folder).
foreach(_input IN ITEMS ALCEDO_SLANG_MODULE ALCEDO_SLANG_GROUP ALCEDO_SLANG_KERNELS
                        ALCEDO_SLANG_OUTPUT_DIR)
    if(NOT ${_input})
        message(FATAL_ERROR "write_slang_kernel_inventory.cmake: ${_input} is not set.")
    endif()
endforeach()

set(_module_name "${ALCEDO_SLANG_GROUP}.spv")
set(_module "${ALCEDO_SLANG_OUTPUT_DIR}/${_module_name}")
file(MAKE_DIRECTORY "${ALCEDO_SLANG_OUTPUT_DIR}")
file(COPY_FILE "${ALCEDO_SLANG_MODULE}" "${_module}")
file(SHA256 "${_module}" _checksum)

string(REPLACE "," ";" _kernels "${ALCEDO_SLANG_KERNELS}")
set(_lines "")
foreach(_kernel IN LISTS _kernels)
    string(APPEND _lines "${_kernel}\t${_module_name}\t${_checksum}\n")
endforeach()
file(WRITE "${ALCEDO_SLANG_OUTPUT_DIR}/${ALCEDO_SLANG_GROUP}.kernels" "${_lines}")

# The depfile of slangc names the intermediate module, with the drive colon escaped
# ("D\:/..."). Ninja accepts a depfile only when it names the first output of the rule, and the
# depfile transform of CMake reads "D\:" in a target as a relative path, so the rule would run on
# every build. The target becomes the module in the kernel folder; the prerequisites stay as
# slangc wrote them.
if(ALCEDO_SLANG_DEPFILE)
    file(READ "${ALCEDO_SLANG_DEPFILE}" _depfile)
    # The first ": " ends the target: an escaped drive colon ("D\:\\...") has no space after it.
    string(FIND "${_depfile}" ": " _separator)
    if(_separator LESS 0)
        message(FATAL_ERROR "write_slang_kernel_inventory.cmake: no target in ${ALCEDO_SLANG_DEPFILE}.")
    endif()
    string(SUBSTRING "${_depfile}" ${_separator} -1 _prerequisites)
    file(WRITE "${ALCEDO_SLANG_DEPFILE}" "${_module}${_prerequisites}")
endif()

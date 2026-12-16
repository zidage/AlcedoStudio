# Script step of alcedo_add_slang_kernels (AlcedoSlangKernels.cmake): copies the kernel module that
# spirv-val accepted into the kernel folder.
#
# Inputs: ALCEDO_SLANG_MODULE (validated module), ALCEDO_SLANG_OUTPUT_MODULE (the module in the
# kernel folder), and optionally ALCEDO_SLANG_DEPFILE (the slangc depfile, whose target is
# rewritten to the module in the kernel folder).
foreach(_input IN ITEMS ALCEDO_SLANG_MODULE ALCEDO_SLANG_OUTPUT_MODULE)
    if(NOT ${_input})
        message(FATAL_ERROR "copy_slang_kernel_module.cmake: ${_input} is not set.")
    endif()
endforeach()

get_filename_component(_output_dir "${ALCEDO_SLANG_OUTPUT_MODULE}" DIRECTORY)
file(MAKE_DIRECTORY "${_output_dir}")
file(COPY_FILE "${ALCEDO_SLANG_MODULE}" "${ALCEDO_SLANG_OUTPUT_MODULE}")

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
        message(FATAL_ERROR "copy_slang_kernel_module.cmake: no target in ${ALCEDO_SLANG_DEPFILE}.")
    endif()
    string(SUBSTRING "${_depfile}" ${_separator} -1 _prerequisites)
    file(WRITE "${ALCEDO_SLANG_DEPFILE}" "${ALCEDO_SLANG_OUTPUT_MODULE}${_prerequisites}")
endif()

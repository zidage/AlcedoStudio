# Script step of alcedo_add_slang_kernels (AlcedoSlangKernels.cmake): writes the kernel inventory
# of one group from the kernel modules in the kernel folder.
#
# Inputs: ALCEDO_SLANG_GROUP, ALCEDO_SLANG_KERNELS (comma-separated kernel names), and
# ALCEDO_SLANG_OUTPUT_DIR (the kernel folder, with <kernel>.spv of each kernel).
foreach(_input IN ITEMS ALCEDO_SLANG_GROUP ALCEDO_SLANG_KERNELS ALCEDO_SLANG_OUTPUT_DIR)
    if(NOT ${_input})
        message(FATAL_ERROR "write_slang_kernel_inventory.cmake: ${_input} is not set.")
    endif()
endforeach()

string(REPLACE "," ";" _kernels "${ALCEDO_SLANG_KERNELS}")
set(_lines "")
foreach(_kernel IN LISTS _kernels)
    set(_module_name "${_kernel}.spv")
    file(SHA256 "${ALCEDO_SLANG_OUTPUT_DIR}/${_module_name}" _checksum)
    string(APPEND _lines "${_kernel}\t${_module_name}\t${_checksum}\n")
endforeach()
file(WRITE "${ALCEDO_SLANG_OUTPUT_DIR}/${ALCEDO_SLANG_GROUP}.kernels" "${_lines}")

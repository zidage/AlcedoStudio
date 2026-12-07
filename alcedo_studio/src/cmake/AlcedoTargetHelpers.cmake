# Alcedo first-party target helpers.
# Included from alcedo_studio/src/CMakeLists.txt after ALCEDO_SRC_ROOT /
# ALCEDO_INCLUDE_ROOT / ALCEDO_BINARY_ROOT are defined. Child manifests must not
# redefine those roots; they may only read them.
#
# Usage:
#   def_library(Name [TYPE STATIC|SHARED] SOURCES src1 src2
#               PUBLIC_DEPS lib1 PRIVATE_DEPS lib2)

if(NOT DEFINED ALCEDO_INCLUDE_ROOT OR "${ALCEDO_INCLUDE_ROOT}" STREQUAL "")
  message(FATAL_ERROR
    "AlcedoTargetHelpers.cmake requires ALCEDO_INCLUDE_ROOT before include()")
endif()

macro(def_library target_name)
  cmake_parse_arguments(ARG "" "TYPE" "SOURCES;PUBLIC_DEPS;PRIVATE_DEPS" ${ARGN})

  if(ARG_TYPE)
    add_library(${target_name} ${ARG_TYPE} ${ARG_SOURCES})
  else()
    add_library(${target_name} ${ARG_SOURCES})
  endif()
  # Stable public include root: never a directory-relative "include" that would
  # change meaning when the declaring CMakeLists lives under a child domain.
  target_include_directories(${target_name} PUBLIC "${ALCEDO_INCLUDE_ROOT}")

  if(ARG_PUBLIC_DEPS)
    target_link_libraries(${target_name} PUBLIC ${ARG_PUBLIC_DEPS})
  endif()

  if(ARG_PRIVATE_DEPS)
    target_link_libraries(${target_name} PRIVATE ${ARG_PRIVATE_DEPS})
  endif()
endmacro()


# Copy the complete linked DLL set beside a Windows executable. The helper
# script safely handles targets whose runtime DLL set is empty.
function(alcedo_copy_linked_runtime_dlls target_name)
  if(NOT WIN32 OR NOT TARGET ${target_name})
    return()
  endif()

  set(_alcedo_runtime_search_dirs "$<TARGET_FILE_DIR:${target_name}>")
  # Submodule lensfun and first-party product DLLs must win over vcpkg/installed.
  # vcpkg lensfun 0.3.4 exports C++ names only; EditRuntimeLens imports the C lf_* API
  # from alcedo_studio/src/third_party/lensfun. Searching vcpkg first yields
  # STATUS_ENTRYPOINT_NOT_FOUND (0xC0000139).
  if(TARGET puerhlab_lensfun)
    list(APPEND _alcedo_runtime_search_dirs "$<TARGET_FILE_DIR:puerhlab_lensfun>")
  endif()
  list(APPEND _alcedo_runtime_search_dirs
    "${CMAKE_BINARY_DIR}/alcedo_studio/src/decoders"
    "${CMAKE_BINARY_DIR}/alcedo_studio/src/edit"
    "${CMAKE_BINARY_DIR}/alcedo_studio/src/image"
    "${CMAKE_BINARY_DIR}/alcedo_studio/src/utils"
  )
  list(APPEND _alcedo_runtime_search_dirs
    "${CMAKE_SOURCE_DIR}/alcedo_studio/third_party/libduckdb-windows"
    "${CMAKE_SOURCE_DIR}/alcedo_studio/third_party/exiv2_x64-windows/bin"
  )
  if(DEFINED VCPKG_INSTALLED_DIR AND DEFINED VCPKG_TARGET_TRIPLET)
    list(APPEND _alcedo_runtime_search_dirs
      "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/$<$<CONFIG:Debug>:debug/>bin"
    )
  endif()
  if(TARGET Qt6::Core)
    list(APPEND _alcedo_runtime_search_dirs "$<TARGET_FILE_DIR:Qt6::Core>")
  endif()
  # ALCEDO_SANITIZER=address with MSVC: the AddressSanitizer runtime DLL of the compiler.
  if(DEFINED ALCEDO_SANITIZER_RUNTIME_DIR)
    list(APPEND _alcedo_runtime_search_dirs "${ALCEDO_SANITIZER_RUNTIME_DIR}")
  endif()

  add_custom_command(TARGET ${target_name} POST_BUILD
    COMMAND ${CMAKE_COMMAND}
      "-DALCEDO_RUNTIME_EXECUTABLE=$<TARGET_FILE:${target_name}>"
      "-DALCEDO_RUNTIME_DLLS=$<JOIN:$<TARGET_RUNTIME_DLLS:${target_name}>,,>"
      "-DALCEDO_RUNTIME_DEST=$<TARGET_FILE_DIR:${target_name}>"
      "-DALCEDO_RUNTIME_SEARCH_DIRS=$<JOIN:${_alcedo_runtime_search_dirs},,>"
      -P "${CMAKE_SOURCE_DIR}/scripts/cmake/copy_linked_runtime_dlls.cmake"
    COMMENT "Alcedo: copy linked runtime DLLs for ${target_name}"
    VERBATIM
  )

  # POST_BUILD runs only when the executable relinks. A change inside a linked DLL that keeps
  # its exports relinks the DLL but not the executable, so the copy beside the executable
  # stays stale. This step copies the linked DLLs again whenever one is newer than the stamp.
  set(_alcedo_runtime_stamp
    "${CMAKE_CURRENT_BINARY_DIR}/${target_name}_runtime_dlls.stamp")
  add_custom_command(
    OUTPUT "${_alcedo_runtime_stamp}"
    COMMAND ${CMAKE_COMMAND}
      "-DALCEDO_RUNTIME_DLLS=$<JOIN:$<TARGET_RUNTIME_DLLS:${target_name}>,,>"
      "-DALCEDO_RUNTIME_DEST=$<TARGET_FILE_DIR:${target_name}>"
      -P "${CMAKE_SOURCE_DIR}/scripts/cmake/copy_linked_runtime_dlls.cmake"
    COMMAND ${CMAKE_COMMAND} -E touch "${_alcedo_runtime_stamp}"
    DEPENDS
      $<TARGET_RUNTIME_DLLS:${target_name}>
      "${CMAKE_SOURCE_DIR}/scripts/cmake/copy_linked_runtime_dlls.cmake"
    COMMENT "Alcedo: refresh linked runtime DLLs for ${target_name}"
    VERBATIM
  )
  add_custom_target(${target_name}_runtime_dlls DEPENDS "${_alcedo_runtime_stamp}")
  add_dependencies(${target_name} ${target_name}_runtime_dlls)
endfunction()

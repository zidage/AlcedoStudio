# Points the Homebrew libraries of a helper executable of the macOS bundle at Contents/Frameworks.
#
# macdeployqt copies the libraries of the bundle executable into Contents/Frameworks and changes
# the library paths of that executable only. A helper executable in Contents/MacOS that links the
# same libraries keeps the absolute paths of the build computer (/opt/homebrew/...), and does not
# start on a Mac without Homebrew.
#
# Input variables (set by an install(CODE) step before this script):
#   ALCEDO_HELPER_EXECUTABLE   the installed helper, for example .../Contents/MacOS/alcedo-gpu-check
#   ALCEDO_FRAMEWORKS_DIR      .../Contents/Frameworks of the same bundle
#
# Each dependency with an absolute path outside /usr/lib and /System must have a file of the same
# name in ALCEDO_FRAMEWORKS_DIR; its path becomes @loader_path/../Frameworks/<name>, the form that
# macdeployqt writes. A library that the bundle does not have stops the install with its name.
# Run before the bundle is signed: the change ends the signature of the helper.

foreach(_required IN ITEMS ALCEDO_HELPER_EXECUTABLE ALCEDO_FRAMEWORKS_DIR)
    if(NOT DEFINED ${_required} OR "${${_required}}" STREQUAL "")
        message(FATAL_ERROR "${_required} is required")
    endif()
endforeach()
if(NOT EXISTS "${ALCEDO_HELPER_EXECUTABLE}")
    message(FATAL_ERROR "Helper executable not found: ${ALCEDO_HELPER_EXECUTABLE}")
endif()

execute_process(
    COMMAND /usr/bin/otool -L "${ALCEDO_HELPER_EXECUTABLE}"
    RESULT_VARIABLE _otool_result
    OUTPUT_VARIABLE _otool_output
    ERROR_VARIABLE _otool_error
)
if(NOT _otool_result EQUAL 0)
    message(FATAL_ERROR "otool failed for ${ALCEDO_HELPER_EXECUTABLE}: ${_otool_error}")
endif()

string(REPLACE "\n" ";" _otool_lines "${_otool_output}")
set(_changed 0)
foreach(_line IN LISTS _otool_lines)
    if(NOT _line MATCHES "^[ \t]+(/[^ ]+) \\(compatibility")
        continue()
    endif()
    set(_dependency "${CMAKE_MATCH_1}")
    if(_dependency MATCHES "^(/usr/lib/|/System/)")
        continue()
    endif()
    get_filename_component(_name "${_dependency}" NAME)
    if(NOT EXISTS "${ALCEDO_FRAMEWORKS_DIR}/${_name}")
        message(FATAL_ERROR
            "${ALCEDO_HELPER_EXECUTABLE} links ${_dependency}, and the bundle has no "
            "${ALCEDO_FRAMEWORKS_DIR}/${_name}. The bundle executable must link the same library, "
            "so that macdeployqt copies it.")
    endif()
    execute_process(
        COMMAND /usr/bin/install_name_tool
                -change "${_dependency}" "@loader_path/../Frameworks/${_name}"
                "${ALCEDO_HELPER_EXECUTABLE}"
        RESULT_VARIABLE _change_result
        ERROR_VARIABLE _change_error
    )
    if(NOT _change_result EQUAL 0)
        message(FATAL_ERROR
            "install_name_tool failed for ${_dependency} of ${ALCEDO_HELPER_EXECUTABLE}: "
            "${_change_error}")
    endif()
    math(EXPR _changed "${_changed} + 1")
endforeach()
message(STATUS
    "Pointed ${_changed} libraries of ${ALCEDO_HELPER_EXECUTABLE} at Contents/Frameworks")

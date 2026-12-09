# Run before compilation, including otherwise up-to-date incremental builds.
# Unknown provenance leaves the fields absent instead of claiming a clean tree.
if(NOT DEFINED TAJS_SOURCE_DIR OR NOT DEFINED TAJS_BUILD_IDENTITY_OUTPUT)
    message(FATAL_ERROR "Build identity requires source and output paths.")
endif()

set(identity "#pragma once\n")
if(EXISTS "${TAJS_SOURCE_DIR}/.git" AND TAJS_GIT_EXECUTABLE AND EXISTS "${TAJS_GIT_EXECUTABLE}")
    execute_process(COMMAND "${TAJS_GIT_EXECUTABLE}" -C "${TAJS_SOURCE_DIR}" rev-parse HEAD
        OUTPUT_VARIABLE revision OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE revision_result ERROR_QUIET)
    execute_process(COMMAND "${TAJS_GIT_EXECUTABLE}" --no-optional-locks -C "${TAJS_SOURCE_DIR}"
        status --porcelain --untracked-files=normal
        OUTPUT_VARIABLE changes RESULT_VARIABLE status_result ERROR_QUIET)
    if(revision_result EQUAL 0 AND status_result EQUAL 0 AND revision MATCHES "^[0-9a-fA-F]+$")
        if(changes STREQUAL "")
            set(dirty "false")
        else()
            set(dirty "true")
        endif()
        string(APPEND identity "\n#define TAJS_SOURCE_REVISION \"${revision}\"\n#define TAJS_SOURCE_DIRTY \"${dirty}\"\n")
    endif()
endif()

get_filename_component(identity_directory "${TAJS_BUILD_IDENTITY_OUTPUT}" DIRECTORY)
file(MAKE_DIRECTORY "${identity_directory}")
# CONFIGURE changes the timestamp only when content differs. Ninja can therefore
# restat this byproduct without rebuilding either consumer on an unchanged tree.
file(CONFIGURE OUTPUT "${TAJS_BUILD_IDENTITY_OUTPUT}" CONTENT "${identity}" @ONLY NEWLINE_STYLE LF)

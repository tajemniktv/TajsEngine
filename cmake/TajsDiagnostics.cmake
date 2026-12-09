include_guard(GLOBAL)

option(TAJS_TRACY "Build the optional Tracy CPU instrumentation client" OFF)
option(TAJS_TRACY_FETCH "Fetch the pinned Tracy source when no local checkout is provided" OFF)
set(TAJS_TRACY_SOURCE_DIR "" CACHE PATH "Tracy 0.15.0 source directory (not the viewer binary directory)")
set(TAJS_TRACY_REVISION "f2a4f2529e7e71844c9e434b877770a21ecf7587")

function(tajs_configure_build_identity target)
    find_package(Git QUIET)
    set(identity_directory "${CMAKE_CURRENT_BINARY_DIR}/generated/${target}-build-identity")
    set(identity_header "${identity_directory}/tajs_build_identity.h")
    set(identity_generator "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/GenerateBuildIdentity.cmake")
    set(identity_command "${CMAKE_COMMAND}"
        "-DTAJS_SOURCE_DIR=${PROJECT_SOURCE_DIR}"
        "-DTAJS_BUILD_IDENTITY_OUTPUT=${identity_header}"
        "-DTAJS_GIT_EXECUTABLE=${GIT_EXECUTABLE}"
        -P "${identity_generator}")
    # Keep compilation-database tooling usable immediately after configuration.
    execute_process(COMMAND ${identity_command} COMMAND_ERROR_IS_FATAL ANY)
    add_custom_target(${target}BuildIdentity
        COMMAND ${identity_command}
        BYPRODUCTS "${identity_header}"
        COMMENT "Refreshing ${target} source identity"
        VERBATIM)
    add_dependencies(${target} ${target}BuildIdentity)
    target_sources(${target} PRIVATE "${identity_header}")
    target_include_directories(${target} PRIVATE "${identity_directory}")
endfunction()

function(tajs_verify_tracy_source source)
    find_package(Git REQUIRED)
    execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${source}" rev-parse HEAD
        OUTPUT_VARIABLE tracy_head OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE tracy_git_result)
    if(NOT tracy_git_result EQUAL 0 OR NOT tracy_head STREQUAL TAJS_TRACY_REVISION)
        message(FATAL_ERROR "Tracy source must be a verifiable checkout pinned to ${TAJS_TRACY_REVISION}; found ${tracy_head}.")
    endif()
    execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${source}" status --porcelain --untracked-files=all
        OUTPUT_VARIABLE tracy_changes OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE tracy_status_result)
    if(NOT tracy_status_result EQUAL 0 OR NOT tracy_changes STREQUAL "")
        message(FATAL_ERROR "Tracy source must be clean, including untracked files. Use an out-of-source build.")
    endif()
endfunction()

function(tajs_configure_diagnostics target)
    if(NOT TAJS_TRACY)
        return()
    endif()
    if(NOT TARGET Tracy::TracyClient)
        # Detailed CPU zones only. No hidden OS sampling, GPU queries, frame-image
        # worker, source upload or LAN listener in an ordinary editor build.
        set(TRACY_ENABLE ON CACHE BOOL "" FORCE)
        set(TRACY_ON_DEMAND ON CACHE BOOL "" FORCE)
        set(TRACY_ONLY_LOCALHOST ON CACHE BOOL "" FORCE)
        set(TRACY_NO_BROADCAST ON CACHE BOOL "" FORCE)
        set(TRACY_NO_CODE_TRANSFER ON CACHE BOOL "" FORCE)
        set(TRACY_NO_SYSTEM_TRACING ON CACHE BOOL "" FORCE)
        set(TRACY_NO_CONTEXT_SWITCH ON CACHE BOOL "" FORCE)
        set(TRACY_NO_SAMPLING ON CACHE BOOL "" FORCE)
        set(TRACY_NO_WAIT_STACKS ON CACHE BOOL "" FORCE)
        set(TRACY_NO_VSYNC_CAPTURE ON CACHE BOOL "" FORCE)
        set(TRACY_NO_FRAME_IMAGE ON CACHE BOOL "" FORCE)
        set(TRACY_NO_EXIT OFF CACHE BOOL "" FORCE)
        set(TRACY_STATIC ON CACHE BOOL "" FORCE)
        set(TRACY_MANUAL_LIFETIME ON CACHE BOOL "" FORCE)
        set(TRACY_NO_CRASH_HANDLER ON CACHE BOOL "" FORCE)
        set(TRACY_CLIENT_PYTHON OFF CACHE BOOL "" FORCE)
        set(TRACY_Fortran OFF CACHE BOOL "" FORCE)
        set(CMAKE_DISABLE_FIND_PACKAGE_rocprofiler-sdk ON)
        if(TAJS_TRACY_SOURCE_DIR)
            if(NOT EXISTS "${TAJS_TRACY_SOURCE_DIR}/public/TracyClient.cpp" OR NOT EXISTS "${TAJS_TRACY_SOURCE_DIR}/LICENSE")
                message(FATAL_ERROR "TAJS_TRACY_SOURCE_DIR must contain the pinned Tracy source and LICENSE.")
            endif()
            set(tracy_source "${TAJS_TRACY_SOURCE_DIR}")
            tajs_verify_tracy_source("${tracy_source}")
            add_subdirectory("${tracy_source}" "${CMAKE_BINARY_DIR}/thirdparty/tracy" EXCLUDE_FROM_ALL)
        elseif(TAJS_TRACY_FETCH)
            include(FetchContent)
            FetchContent_Declare(tajs_tracy GIT_REPOSITORY https://github.com/wolfpld/tracy.git
                GIT_TAG "${TAJS_TRACY_REVISION}" GIT_SHALLOW FALSE)
            FetchContent_MakeAvailable(tajs_tracy)
            set(tracy_source "${tajs_tracy_SOURCE_DIR}")
            tajs_verify_tracy_source("${tracy_source}")
        else()
            message(FATAL_ERROR "Set TAJS_TRACY_SOURCE_DIR to the pinned source, or explicitly enable TAJS_TRACY_FETCH.")
        endif()
        # BSD-3-Clause: ship the copyright, terms and disclaimer with binaries.
        install(FILES "${tracy_source}/LICENSE" DESTINATION assets RENAME Tracy.LICENSE.txt)
    endif()
    target_link_libraries(${target} PUBLIC Tracy::TracyClient)
    target_compile_definitions(${target} PUBLIC TAJS_TRACY_ENABLED=1)
endfunction()

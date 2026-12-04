function(tajs_engine_sources output root)
    file(GLOB_RECURSE files LIST_DIRECTORIES false ${ARGN}
        "${root}/*.c" "${root}/*.cc" "${root}/*.cpp" "${root}/*.cxx"
        "${root}/*.h" "${root}/*.hh" "${root}/*.hpp" "${root}/*.hxx" "${root}/*.inl" "${root}/*.inc"
        "${root}/*.slang" "${root}/*.slangh"
    )
    set(${output} "${files}" PARENT_SCOPE)
endfunction()

if(CMAKE_SCRIPT_MODE_FILE)
    if(NOT IS_DIRECTORY "${ENGINE_ROOT}")
        message(FATAL_ERROR "CheckEngineBoundary requires an engine source directory.")
    endif()
    tajs_engine_sources(engine_sources "${ENGINE_ROOT}")
    set(include_pattern "^[ 	]*#[ 	]*include[ 	]*[<\"]")
    foreach(source IN LISTS engine_sources)
        file(STRINGS "${source}" includes REGEX "${include_pattern}")
        foreach(include_line IN LISTS includes)
            string(REPLACE "\\" "/" include_path "${include_line}")
            string(TOLOWER "${include_path}" include_path)
            if(include_path MATCHES "${include_pattern}([^>\"]*/)?editor/")
                file(RELATIVE_PATH relative_source "${ENGINE_ROOT}" "${source}")
                message(FATAL_ERROR "engine/${relative_source} depends on the editor: ${include_line}")
            endif()
        endforeach()
    endforeach()
endif()

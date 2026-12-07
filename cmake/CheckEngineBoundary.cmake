function(tajs_engine_sources output root)
    file(GLOB_RECURSE files LIST_DIRECTORIES false ${ARGN}
            "${root}/*.c" "${root}/*.cc" "${root}/*.cpp" "${root}/*.cxx"
            "${root}/*.h" "${root}/*.hh" "${root}/*.hpp" "${root}/*.hxx" "${root}/*.inl" "${root}/*.inc"
            "${root}/*.slang" "${root}/*.slangh"
    )
    set(${output} "${files}" PARENT_SCOPE)
endfunction()

if (CMAKE_SCRIPT_MODE_FILE)
    if (NOT IS_DIRECTORY "${ENGINE_ROOT}")
        message(FATAL_ERROR "CheckEngineBoundary requires an engine source directory.")
    endif ()
    tajs_engine_sources(engine_sources "${ENGINE_ROOT}")
    set(include_pattern "^[ 	]*#[ 	]*include[ 	]*[<\"]")
    set(import_pattern "^[ 	]*(__exported[ 	]+)?import[ 	]+")
    foreach (source IN LISTS engine_sources)
        file(RELATIVE_PATH relative_source "${ENGINE_ROOT}" "${source}")
        file(STRINGS "${source}" dependencies REGEX "${include_pattern}|${import_pattern}")
        foreach (line IN LISTS dependencies)
            string(REPLACE "\\" "/" dependency "${line}")
            string(TOLOWER "${dependency}" dependency)
            if (dependency MATCHES "${include_pattern}([^>\"]*/)?editor/" OR
            (source MATCHES "[.]slang$" AND
                    dependency MATCHES "${import_pattern}(editor([./;]|[ 	])|\"([^\"]*/)?editor/)"))
                message(FATAL_ERROR "engine/${relative_source} depends on the editor: ${line}")
            endif ()
            if (relative_source MATCHES "^platform/" AND
                dependency MATCHES "${include_pattern}([^>\"]*/)?(ui|graphics|renderer)/")
                message(FATAL_ERROR "engine/${relative_source} depends on a user of the platform: ${line}")
            endif ()
            if (relative_source MATCHES "^graphics/" AND
                dependency MATCHES "${include_pattern}([^>\"]*/)?(platform|ui|renderer)/")
                message(FATAL_ERROR "engine/${relative_source} crosses the graphics backend boundary: ${line}")
            endif ()
            if (relative_source MATCHES "^assets/" AND
                dependency MATCHES "${include_pattern}([^>\"]*/)?(scene|project|renderer|graphics|ui)/")
                message(FATAL_ERROR "engine/${relative_source} depends on a higher-level module: ${line}")
            endif ()
            if (relative_source MATCHES "^entity_graph/" AND
                dependency MATCHES "${include_pattern}([^>\"]*/)?(assets|scene|project|renderer|graphics|platform|ui)/")
                message(FATAL_ERROR "engine/${relative_source} depends on a higher-level module: ${line}")
            endif ()
            if (relative_source MATCHES "^platform/" AND
                dependency MATCHES "${include_pattern}([^>\"]*/)?(assets|entity_graph|scene|project|renderer|graphics|ui)/")
                message(FATAL_ERROR "engine/${relative_source} depends on a higher-level module: ${line}")
            endif ()
            if (relative_source MATCHES "^graphics/" AND
                dependency MATCHES "${include_pattern}([^>\"]*/)?(entity_graph|scene|project|renderer|ui)/")
                message(FATAL_ERROR "engine/${relative_source} depends on a higher-level module: ${line}")
            endif ()
        endforeach ()
    endforeach ()
endif ()

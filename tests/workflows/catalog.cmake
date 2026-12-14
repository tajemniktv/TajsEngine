function(catalog_read path output)
    execute_process(COMMAND "${ENGINE}" --storage read "${path}"
        COMMAND_ERROR_IS_FATAL ANY OUTPUT_VARIABLE json)
    set("${output}" "${json}" PARENT_SCOPE)
endfunction()

function(catalog_sha256 path output)
    catalog_read("${path}" json)
    string(SHA256 hash "${json}")
    set("${output}" "${hash}" PARENT_SCOPE)
endfunction()

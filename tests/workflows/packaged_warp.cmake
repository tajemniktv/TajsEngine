execute_process(COMMAND "${ENGINE}" --graphics-info --warp
    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE errors TIMEOUT 45)
message("${output}")
if(NOT status STREQUAL "0")
    message(FATAL_ERROR "WARP device probe exited with ${status}: ${errors}")
endif()

string(REGEX MATCH "(^|\n)WARP runtime: [^\r\n]+" runtime "${output}")
string(STRIP "${runtime}" runtime)
if(NOT runtime STREQUAL "WARP runtime: NuGet ${WARP_VERSION}")
    message(FATAL_ERROR "Expected packaged WARP ${WARP_VERSION}; observed '${runtime}'.\n${errors}")
endif()

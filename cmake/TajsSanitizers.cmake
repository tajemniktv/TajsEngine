option(TAJS_ADDRESS_SANITIZER "Instrument first-party native code with AddressSanitizer" OFF)
if(TAJS_ADDRESS_SANITIZER)
    if(TAJS_COVERAGE OR NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        message(FATAL_ERROR "The AddressSanitizer configuration requires clang-cl and is independent of coverage.")
    endif()
    execute_process(COMMAND "${CMAKE_CXX_COMPILER}" /clang:--print-resource-dir
        OUTPUT_VARIABLE resource_dir OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
    set(tajs_asan_dir "${resource_dir}/lib/windows")
    set(tajs_asan_runtime "${tajs_asan_dir}/clang_rt.asan_dynamic-x86_64.dll")
    if(NOT EXISTS "${tajs_asan_runtime}")
        message(FATAL_ERROR "Missing matching AddressSanitizer runtime: ${tajs_asan_runtime}")
    endif()
endif()

function(tajs_sanitize target)
    if(NOT TAJS_ADDRESS_SANITIZER)
        return()
    endif()
    # Clang 22's Windows fake-stack instrumentation can break C++ rethrows.
    # Keep heap, stack and use-after-scope checking enabled.
    target_compile_options("${target}" PRIVATE /fsanitize=address /clang:-fsanitize-address-use-after-return=never)
    # Keep MSVC container annotations ABI-compatible with the uninstrumented
    # codec libraries and GoogleTest. Clang still instruments memory access.
    target_compile_definitions("${target}" PRIVATE _DISABLE_STL_ANNOTATION)
    get_target_property(kind "${target}" TYPE)
    if(kind STREQUAL "EXECUTABLE")
        add_dependencies("${target}" tajs_asan_runtime)
        set(thunk "${tajs_asan_dir}/clang_rt.asan_dynamic_runtime_thunk-x86_64.lib")
        target_link_libraries("${target}" PRIVATE "${tajs_asan_dir}/clang_rt.asan_dynamic-x86_64.lib")
        target_link_options("${target}" PRIVATE "/WHOLEARCHIVE:${thunk}" /INCREMENTAL:NO)
    endif()
endfunction()

if(TAJS_ADDRESS_SANITIZER)
    # All application executables share the same output directory.
    add_custom_target(tajs_asan_runtime ALL
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${tajs_asan_runtime}" "${CMAKE_BINARY_DIR}"
        VERBATIM)
endif()

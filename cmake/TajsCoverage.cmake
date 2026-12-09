# Opt-in CPU source coverage. Slang and third-party targets are not instrumented.
option(TAJS_COVERAGE "Instrument first-party CPU targets for LLVM source coverage" OFF)

if(TAJS_COVERAGE)
    if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        message(FATAL_ERROR "TAJS_COVERAGE requires Clang or clang-cl.")
    endif()
    if(CMAKE_CONFIGURATION_TYPES)
        message(FATAL_ERROR "TAJS_COVERAGE requires a single-config build (use the Ninja coverage presets).")
    endif()
    if(WIN32)
        if(NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
            message(FATAL_ERROR "Windows coverage requires clang-cl and the x64 MSVC ABI.")
        endif()
        # Portable ECS bypasses the full engine's platform check. Reject ARM64
        # and ARM64EC before selecting the x86-64 profiling runtime.
        include(CheckCXXSourceCompiles)
        check_cxx_source_compiles([=[
            #if defined(_M_ARM64EC) || defined(__arm64ec__) || defined(_M_ARM64) || defined(__aarch64__)
            #error Coverage does not support Windows ARM64 or ARM64EC
            #endif
            #if !defined(_M_X64) && !defined(__x86_64__)
            #error Coverage requires an x64 compiler target
            #endif
            int main() { return 0; }
        ]=] tajs_coverage_x64)
        if(NOT tajs_coverage_x64)
            message(FATAL_ERROR "Windows coverage requires an x64 (not ARM64/ARM64EC) compiler target.")
        endif()
        execute_process(COMMAND "${CMAKE_CXX_COMPILER}" /clang:--print-resource-dir
            OUTPUT_VARIABLE tajs_coverage_resource_dir OUTPUT_STRIP_TRAILING_WHITESPACE
            COMMAND_ERROR_IS_FATAL ANY)
        set(tajs_coverage_runtime_dir "${tajs_coverage_resource_dir}/lib/windows")
        set(tajs_coverage_runtime "${tajs_coverage_runtime_dir}/clang_rt.profile-x86_64.lib")
        if(NOT EXISTS "${tajs_coverage_runtime}")
            message(FATAL_ERROR "LLVM coverage runtime not found: ${tajs_coverage_runtime}")
        endif()
    endif()
endif()

function(tajs_coverage_target target)
    if(NOT TAJS_COVERAGE)
        return()
    endif()
    get_target_property(kind "${target}" TYPE)
    if(NOT kind MATCHES "^(EXECUTABLE|STATIC_LIBRARY)$")
        return()
    endif()
    if(WIN32)
        target_compile_options("${target}" PRIVATE /clang:-fprofile-instr-generate /clang:-fcoverage-mapping)
        if(kind STREQUAL "EXECUTABLE")
            # CMake invokes link.exe/lld-link directly, not the clang-cl driver.
            target_link_directories("${target}" PRIVATE "${tajs_coverage_runtime_dir}")
            target_link_libraries("${target}" PRIVATE "${tajs_coverage_runtime}")
        endif()
    else()
        target_compile_options("${target}" PRIVATE -fprofile-instr-generate -fcoverage-mapping)
        if(kind STREQUAL "EXECUTABLE")
            target_link_options("${target}" PRIVATE -fprofile-instr-generate)
        endif()
    endif()
    if(kind STREQUAL "EXECUTABLE")
        set_property(GLOBAL APPEND_STRING PROPERTY TAJS_COVERAGE_TARGETS
            "${target}\t$<TARGET_FILE:${target}>\n")
    endif()
endfunction()

function(tajs_coverage_finish)
    if(TAJS_COVERAGE)
        get_property(entries GLOBAL PROPERTY TAJS_COVERAGE_TARGETS)
        file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/coverage-targets.tsv" CONTENT "${entries}")
    endif()
endfunction()

# Public headers are vendored separately from AMD's signed runtime providers.
# Pin immutable upstream bytes, including the binary redistribution notice.
option(TAJS_FSR "Package the AMD FSR upscaling and frame-generation providers" ON)
set(TAJS_FSR_REVISION "7539ae8b6568ad29ed78a753404351daf3b5cca7")
set(TAJS_FSR_RUNTIME_DIR "${TAJS_GRAPHICS_TOOLCHAIN_DIR}/fsr-2.4.0")

function(tajs_fsr_provider name sha256)
    set(path "${TAJS_FSR_RUNTIME_DIR}/amd_fidelityfx_${name}_dx12.dll")
    file(MAKE_DIRECTORY "${TAJS_FSR_RUNTIME_DIR}")
    file(LOCK "${TAJS_FSR_RUNTIME_DIR}/download.lock" GUARD FUNCTION TIMEOUT 120)
    if(NOT EXISTS "${path}")
        if(NOT TAJS_GRAPHICS_DOWNLOADS)
            message(FATAL_ERROR "Missing pinned FSR provider ${path}. Populate the cache or enable TAJS_GRAPHICS_DOWNLOADS.")
        endif()
        set(url "https://raw.githubusercontent.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/${TAJS_FSR_REVISION}/Kits/FidelityFX/signedbin/amd_fidelityfx_${name}_dx12.dll")
        file(DOWNLOAD "${url}" "${path}.part" STATUS status TLS_VERIFY ON TIMEOUT 600 INACTIVITY_TIMEOUT 60)
        list(GET status 0 result)
        if(NOT result EQUAL 0)
            file(REMOVE "${path}.part")
            message(FATAL_ERROR "Downloading AMD FSR ${name} failed: ${status}")
        endif()
        file(SHA256 "${path}.part" actual)
        if(NOT actual STREQUAL sha256)
            file(REMOVE "${path}.part")
            message(FATAL_ERROR "SHA256 mismatch for AMD FSR ${name}: ${actual}")
        endif()
        file(RENAME "${path}.part" "${path}")
    endif()
    file(SHA256 "${path}" actual)
    if(NOT actual STREQUAL sha256)
        message(FATAL_ERROR "Cached AMD FSR ${name} has the wrong SHA256. Remove ${path} and configure again.")
    endif()
    set(TAJS_FSR_DLLS ${TAJS_FSR_DLLS} "${path}" PARENT_SCOPE)
endfunction()

if(TAJS_FSR)
    tajs_fsr_provider(loader e2191d3c0828be45eb8affd4e3ec0378f2293adc345b772a7170edcf3b021ecb)
    tajs_fsr_provider(upscaler aad4fccccb29084a655f9a4f9f613bd22c8c03fb4a0f8840148cc6543b4ccace)
    tajs_fsr_provider(framegeneration e6843252f58b0341a0d80f6a20bc0d840643ee95bc48c22cac08745344577bb6)
    install(FILES ${TAJS_FSR_DLLS} DESTINATION .)
    install(FILES "${PROJECT_SOURCE_DIR}/thirdparty/amd-fsr-api/docs/license.md" DESTINATION assets RENAME AMD-FSR.LICENSE.md)
endif()

function(tajs_fsr_runtime target executable)
    if(TAJS_FSR)
        add_custom_target(${target}
            COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:${executable}>/assets"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${TAJS_FSR_DLLS} "$<TARGET_FILE_DIR:${executable}>"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "${PROJECT_SOURCE_DIR}/thirdparty/amd-fsr-api/docs/license.md"
                "$<TARGET_FILE_DIR:${executable}>/assets/AMD-FSR.LICENSE.md"
            VERBATIM)
    else()
        add_custom_target(${target})
    endif()
endfunction()

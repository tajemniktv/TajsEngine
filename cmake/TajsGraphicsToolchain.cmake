# Project-local, reproducible graphics tools.
# Update versions and archive hashes together; never resolve a moving "latest" at configure time.
set(TAJS_GRAPHICS_TOOLCHAIN_DIR "${PROJECT_SOURCE_DIR}/.codex/tools/graphics" CACHE PATH
    "Download cache and extracted Agility SDK, WARP, Slang, and DXC packages")
option(TAJS_GRAPHICS_DOWNLOADS "Download missing pinned graphics toolchain packages" ON)
set(TAJS_AGILITY_VERSION "1.722.1-preview")
set(TAJS_AGILITY_SDK_VERSION 722)
set(TAJS_WARP_VERSION "1.0.13")
set(TAJS_SLANG_VERSION "2026.23.1")
set(TAJS_DXC_VERSION "1.10.2611")
set(TAJS_SHADER_PROFILE "sm_6_8")

function(tajs_graphics_package name version url sha256 sentinel output)
    file(MAKE_DIRECTORY "${TAJS_GRAPHICS_TOOLCHAIN_DIR}")
    file(LOCK "${TAJS_GRAPHICS_TOOLCHAIN_DIR}/download.lock" GUARD FUNCTION TIMEOUT 120)
    set(archive "${TAJS_GRAPHICS_TOOLCHAIN_DIR}/${name}-${version}.zip")
    set(directory "${TAJS_GRAPHICS_TOOLCHAIN_DIR}/${name}-${version}")
    if(NOT EXISTS "${archive}")
        if(NOT TAJS_GRAPHICS_DOWNLOADS)
            message(FATAL_ERROR "Missing graphics package ${archive}. Enable TAJS_GRAPHICS_DOWNLOADS or populate the pinned archive cache.")
        endif()
        message(STATUS "Downloading ${name} ${version}")
        file(DOWNLOAD "${url}" "${archive}.part" STATUS download_status TLS_VERIFY ON
             TIMEOUT 600 INACTIVITY_TIMEOUT 60)
        list(GET download_status 0 download_code)
        if(NOT download_code EQUAL 0)
            file(REMOVE "${archive}.part")
            message(FATAL_ERROR "Downloading ${name} ${version} failed: ${download_status}")
        endif()
        file(SHA256 "${archive}.part" downloaded_hash)
        if(NOT downloaded_hash STREQUAL sha256)
            file(REMOVE "${archive}.part")
            message(FATAL_ERROR "SHA256 mismatch for ${name} ${version}: expected ${sha256}, received ${downloaded_hash}.")
        endif()
        file(RENAME "${archive}.part" "${archive}")
    endif()
    file(SHA256 "${archive}" archive_hash)
    if(NOT archive_hash STREQUAL sha256)
        message(FATAL_ERROR "Cached graphics package ${archive} has the wrong SHA256. Remove that archive and configure again.")
    endif()
    set(extracted_hash "")
    if(EXISTS "${directory}/tajs-archive.sha256")
        file(READ "${directory}/tajs-archive.sha256" extracted_hash)
    endif()
    if(NOT extracted_hash STREQUAL sha256 OR NOT EXISTS "${directory}/${sentinel}")
        file(MAKE_DIRECTORY "${directory}")
        file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${directory}")
        if(NOT EXISTS "${directory}/${sentinel}")
            message(FATAL_ERROR "Graphics package ${name} ${version} does not contain ${sentinel}.")
        endif()
        file(WRITE "${directory}/tajs-archive.sha256" "${sha256}")
    endif()
    set(${output} "${directory}" PARENT_SCOPE)
endfunction()

tajs_graphics_package(agility "${TAJS_AGILITY_VERSION}"
    "https://api.nuget.org/v3-flatcontainer/microsoft.direct3d.d3d12/${TAJS_AGILITY_VERSION}/microsoft.direct3d.d3d12.${TAJS_AGILITY_VERSION}.nupkg"
    fb20dcbe0fe51e489b0c3985fd8f7e4010e493153bbd99725c466a4b4932da16
    build/native/bin/x64/D3D12Core.dll TAJS_AGILITY_ROOT)
if(TAJS_PACKAGED_WARP)
    tajs_graphics_package(warp "${TAJS_WARP_VERSION}"
        "https://api.nuget.org/v3-flatcontainer/microsoft.direct3d.warp/${TAJS_WARP_VERSION}/microsoft.direct3d.warp.${TAJS_WARP_VERSION}.nupkg"
        63231c48b0573ba4c078f69cd10a4059a0fee3427107b8219e5e80ab75bd304b
        build/native/bin/x64/d3d10warp.dll TAJS_WARP_ROOT)
    set(TAJS_WARP_DLL "${TAJS_WARP_ROOT}/build/native/bin/x64/d3d10warp.dll")
    message(STATUS "Developer WARP runtime: ${TAJS_WARP_VERSION}")
endif()
tajs_graphics_package(slang "${TAJS_SLANG_VERSION}"
    "https://github.com/shader-slang/slang/releases/download/v${TAJS_SLANG_VERSION}/slang-${TAJS_SLANG_VERSION}-windows-x86_64.zip"
    88957ecbd51e0c45f6eab1c884138dc8a8f77a7f6b8963c9f01931a12e2eca43
    bin/slangc.exe TAJS_SLANG_ROOT)
tajs_graphics_package(dxc "${TAJS_DXC_VERSION}"
    "https://github.com/microsoft/DirectXShaderCompiler/releases/download/v${TAJS_DXC_VERSION}/dxc_2026_11_26.zip"
    c3a3a2ae487b80907671eb2b141749a875fe316f50de228d1bf20eb96374f113
    bin/x64/dxcompiler.dll TAJS_DXC_ROOT)

set(TAJS_SLANG_COMPILER "${TAJS_SLANG_ROOT}/bin/slangc.exe")
set(TAJS_DXC_LIBRARY_DIR "${TAJS_DXC_ROOT}/bin/x64")
set(TAJS_AGILITY_RUNTIME_DIR "${TAJS_AGILITY_ROOT}/build/native/bin/x64")
message(STATUS "Graphics: Agility ${TAJS_AGILITY_VERSION}, Slang ${TAJS_SLANG_VERSION}, DXC ${TAJS_DXC_VERSION}, ${TAJS_SHADER_PROFILE}")

add_library(tajs_graphics_sdk INTERFACE)
add_library(Tajs::GraphicsSDK ALIAS tajs_graphics_sdk)
# These headers must precede the Windows SDK's D3D12 headers, including for library consumers.
target_include_directories(tajs_graphics_sdk SYSTEM BEFORE INTERFACE "${TAJS_AGILITY_ROOT}/build/native/include")
target_compile_definitions(tajs_graphics_sdk INTERFACE TAJS_D3D12_SDK_VERSION=${TAJS_AGILITY_SDK_VERSION})

# One copy target per executable directory avoids races between parallel test links.
# Debug layers are available in developer builds, but deliberately absent from install().
function(tajs_graphics_runtime target executable)
    set(warp_stage)
    if(TAJS_PACKAGED_WARP)
        list(APPEND warp_stage
            COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:${executable}>/WARP"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${TAJS_WARP_DLL}" "$<TARGET_FILE_DIR:${executable}>/WARP/d3d10warp.dll"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "${TAJS_WARP_ROOT}/LICENSE.TXT" "$<TARGET_FILE_DIR:${executable}>/WARP/WARP.LICENSE.txt")
    endif()
    add_custom_target(${target}
        COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:${executable}>/D3D12"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${TAJS_AGILITY_RUNTIME_DIR}/D3D12Core.dll"
            "${TAJS_AGILITY_RUNTIME_DIR}/d3d12SDKLayers.dll"
            "$<TARGET_FILE_DIR:${executable}>/D3D12"
        ${warp_stage}
        VERBATIM)
endfunction()

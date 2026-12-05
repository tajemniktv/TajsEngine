cmake_minimum_required(VERSION 4.4)
project(TajsEngine LANGUAGES CXX)

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "TajsEngine requires a Windows x64 target.")
endif()

string(TOLOWER "${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}" target_architecture)
if(target_architecture STREQUAL "")
    include(CheckCXXSourceCompiles)
    check_cxx_source_compiles([=[
        #if defined(_M_ARM64EC) || (!defined(_M_X64) && !defined(__x86_64__))
        #error The compiler target does not use the x64 ABI
        #endif
        int main() { return 0; }
    ]=] tajs_target_x64)
    if(tajs_target_x64)
        set(target_architecture x64)
    endif()
endif()
if(NOT target_architecture MATCHES "^(x64|x86_64|amd64)$")
    message(FATAL_ERROR "TajsEngine requires a Windows x64 target.")
endif()

add_subdirectory(engine)

add_library(tajs_capture STATIC
    tools/capture/capture.cpp
    tools/capture/capture_report.cpp
)
add_library(Tajs::Capture ALIAS tajs_capture)
target_link_libraries(tajs_capture PUBLIC Tajs::Engine)
if(MSVC)
    target_compile_options(tajs_capture PRIVATE /W4 /permissive-)
endif()

add_executable(TajsEngine
    editor/main.cpp
    editor/asset_thumbnails.cpp
    editor/editor.cpp
    editor/editor_commands.cpp
    editor/editor_shortcuts.cpp
    editor/render_preferences.cpp
    editor/scene_tools.cpp
    editor/translate_gizmo.cpp
    editor/tajsengine.manifest
    editor/ui_script.cpp
    editor/workspace.cpp
    editor/workspace_assets.cpp
    editor/workspace_layout.cpp
    editor/workspace_panels.cpp
)
target_link_libraries(TajsEngine PRIVATE Tajs::Capture)
if(MSVC)
    target_compile_options(TajsEngine PRIVATE /W4 /permissive-)
endif()

find_program(SLANG_COMPILER NAMES slangc REQUIRED
    DOC "Slang compiler with DXIL target support"
)

set(shader_renderer_dir "${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer")
set(shader_frame_dir "${shader_renderer_dir}/frame")
set(shader_notices "${CMAKE_CURRENT_BINARY_DIR}/generated/third-party-notices.txt")
file(GENERATE OUTPUT "${shader_notices}" CONTENT [=[
Third-party shader notices

Intel ASSAO sampling pattern (ambient_occlusion.slang)
Copyright (c) 2016, Intel Corporation

Environment BRDF fit used by Godot's mobile renderer (pbr.slang)
Copyright (c) 2014-present Godot Engine contributors
Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.
]=])

configure_file(thirdparty/cgltf/LICENSE "${CMAKE_CURRENT_BINARY_DIR}/generated/cgltf.LICENSE.txt" COPYONLY)
configure_file(thirdparty/nlohmann/LICENSE.MIT "${CMAKE_CURRENT_BINARY_DIR}/generated/nlohmann-json.LICENSE.txt" COPYONLY)
set(viewer_assets
    "${CMAKE_CURRENT_BINARY_DIR}/generated/cgltf.LICENSE.txt"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/nlohmann-json.LICENSE.txt"
    "${CMAKE_CURRENT_SOURCE_DIR}/editor/scenes/textured.gltf"
    "${shader_notices}"
)

set(legacy_lab_fixtures
    "${CMAKE_CURRENT_SOURCE_DIR}/editor/scenes/native-textured.scene"
    "${CMAKE_CURRENT_SOURCE_DIR}/editor/scenes/lab.tajsassets"
    "${CMAKE_CURRENT_SOURCE_DIR}/editor/scenes/cornell.scene"
    "${CMAKE_CURRENT_SOURCE_DIR}/editor/scenes/lab.tajsproject"
    "${CMAKE_CURRENT_SOURCE_DIR}/editor/scenes/courtyard.scene"
    "${CMAKE_CURRENT_SOURCE_DIR}/editor/scenes/fixture.scene"
    "${CMAKE_CURRENT_SOURCE_DIR}/editor/scenes/material-studio.scene"
    "${CMAKE_CURRENT_SOURCE_DIR}/editor/scenes/transmission-lab.scene"
    "${CMAKE_CURRENT_SOURCE_DIR}/editor/scenes/material-checks.scene"
)

function(tajs_shader source entry stage)
    set(variant "")
    set(shader_defines "")
    if(ARGN)
        set(variant "-extended")
        set(shader_defines "-DTAJS_EXTENDED_MATERIAL_BINDINGS=1")
    endif()
    set(output "${CMAKE_CURRENT_BINARY_DIR}/shaders/${entry}${variant}.dxil")
    add_custom_command(OUTPUT "${output}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/shaders"
        COMMAND "${SLANG_COMPILER}" "${source}" -I "${shader_renderer_dir}"
            -entry "${entry}" -stage "${stage}" -target dxil -profile sm_6_0
            ${shader_defines} -matrix-layout-row-major -depfile "${output}.d" -o "${output}"
        DEPENDS "${source}" "${SLANG_COMPILER}"
        DEPFILE "${output}.d"
        VERBATIM
    )
    list(APPEND viewer_assets "${output}")
    if(NOT ARGN AND entry MATCHES "^(ShadowCoverage|HardVisibility|FilteredVisibility|SoftVisibility|RayVisibility|RayAmbientOcclusion|UpdateDiffuseProbes|SurfaceProducts|MaterialPreview|HybridReflections|TraceReference|Shade)$")
        tajs_shader("${source}" "${entry}" "${stage}" EXTENDED)
    endif()
    set(viewer_assets ${viewer_assets} PARENT_SCOPE)
endfunction()

set(shadow_source "${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/shadows/shadow.slang")
tajs_shader("${shadow_source}" ShadowVertex vertex)
tajs_shader("${shadow_source}" ShadowCoverage fragment)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/shadows/local_shadow_vertex.slang" LocalShadowVertex vertex)
tajs_shader("${shadow_source}" HardVisibility fragment)
tajs_shader("${shadow_source}" FilteredVisibility fragment)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/shadows/soft_shadow.slang" SoftVisibility fragment)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/transport/ray_shadow.slang" RayVisibility fragment)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/indirect/ambient_occlusion.slang" AmbientOcclusion fragment)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/indirect/ray_ambient_occlusion.slang" RayAmbientOcclusion fragment)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/indirect/diffuse_probes.slang" UpdateDiffuseProbes fragment)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/indirect/screen_reflections.slang" ScreenReflections fragment)
tajs_shader("${shader_frame_dir}/surface.slang" SurfaceVertex vertex)
tajs_shader("${shader_frame_dir}/surface.slang" SurfaceProducts fragment)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/visibility/frustum_culling.slang" CullInstances compute)
tajs_shader("${shader_frame_dir}/material_preview.slang" MaterialPreview fragment)
tajs_shader("${shader_frame_dir}/sky_preview.slang" SkyPreview fragment)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/indirect/hybrid_reflections.slang" HybridReflections fragment)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/reconstruction/temporal_resolve.slang" TemporalResolve fragment)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/transport/path_reference.slang" TraceReference fragment)
tajs_shader("${shader_frame_dir}/lighting.slang" ViewVertex vertex)
tajs_shader("${shader_frame_dir}/lighting.slang" Shade fragment)
tajs_shader("${shader_frame_dir}/preview.slang" PreviewVertex vertex)
tajs_shader("${shader_frame_dir}/preview.slang" PreviewPixel fragment)
tajs_shader("${shader_frame_dir}/outline.slang" OutlineVertex vertex)
tajs_shader("${shader_frame_dir}/outline.slang" OutlinePixel fragment)
tajs_shader("${shader_frame_dir}/viewport_overlay.slang" OverlayVertex vertex)
tajs_shader("${shader_frame_dir}/viewport_overlay.slang" OverlayPixel fragment)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/ui/composite.slang" UiCompositeVertex vertex)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/ui/composite.slang" UiCompositePixel fragment)

include(CTest)
set(staged_assets ${viewer_assets})
if(BUILD_TESTING)
    list(APPEND staged_assets ${legacy_lab_fixtures})
endif()

add_custom_target(TajsEngineAssets
    COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:TajsEngine>/assets"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${staged_assets} "$<TARGET_FILE_DIR:TajsEngine>/assets"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/editor/scenes/Lab" "$<TARGET_FILE_DIR:TajsEngine>/assets/Lab"
    DEPENDS ${staged_assets}
    VERBATIM
)
add_dependencies(TajsEngine TajsEngineAssets)

install(TARGETS TajsEngine RUNTIME DESTINATION .)
install(FILES ${viewer_assets} DESTINATION assets)
install(DIRECTORY editor/scenes/Lab DESTINATION assets)

if(BUILD_TESTING)
    add_subdirectory(tests)
endif()

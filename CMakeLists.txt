cmake_minimum_required(VERSION 4.4)
set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT Embedded CACHE STRING "MSVC ABI object debug information format")
project(TajsEngine LANGUAGES C CXX)

include(cmake/TajsCoverage.cmake)

add_library(tajs_ecs INTERFACE)
add_library(Tajs::ECS ALIAS tajs_ecs)
target_compile_features(tajs_ecs INTERFACE cxx_std_23)
target_include_directories(tajs_ecs INTERFACE "${PROJECT_SOURCE_DIR}")

option(TAJS_ECS_ONLY "Build the portable TajsECS tests and benchmark without the Windows engine" OFF)
if(TAJS_ECS_ONLY)
    include(CTest)
    add_executable(tajs_ecs_benchmark tests/ecs_benchmark.cpp)
    target_link_libraries(tajs_ecs_benchmark PRIVATE Tajs::ECS)
    if(BUILD_TESTING)
        add_executable(tajs_ecs_core_test tests/ecs_core.cpp)
        target_link_libraries(tajs_ecs_core_test PRIVATE Tajs::ECS)
        add_test(NAME ecs.core COMMAND tajs_ecs_core_test)
    endif()
    tajs_coverage_target(tajs_ecs_benchmark)
    if(BUILD_TESTING)
        tajs_coverage_target(tajs_ecs_core_test)
    endif()
    tajs_coverage_finish()
    return()
endif()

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

include(cmake/TajsToolchain.cmake)
include(cmake/TajsGraphicsToolchain.cmake)
include(cmake/TajsFsr.cmake)
include(cmake/asset_codecs.cmake)
include(cmake/TajsDiagnostics.cmake)
include(cmake/TajsProfilerAdapters.cmake)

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
    editor/editor_windows.cpp
    editor/asset_document_preview.cpp
    editor/asset_import.cpp
    editor/asset_preview_source.cpp
    editor/asset_thumbnails.cpp
    editor/content_browser.cpp
    editor/editor.cpp
    editor/editor_commands.cpp
    editor/editor_project.cpp
    editor/level_transform.cpp
    editor/level_viewport.cpp
    editor/editor_shortcuts.cpp
    editor/render_preferences.cpp
    editor/scene_tools.cpp
    editor/transform_gizmo.cpp
    editor/tajsengine.manifest
    editor/ui_script.cpp
    editor/workspace.cpp
    editor/workspace_assets.cpp
    editor/workspace_content.cpp
    editor/workspace_layout.cpp
    editor/workspace_panels.cpp
    editor/diagnostics/diagnostics.cpp
    editor/diagnostics/retained_history.cpp
    editor/diagnostics/diagnostics_panel.cpp
)
target_link_libraries(TajsEngine PRIVATE Tajs::Capture)
target_include_directories(TajsEngine SYSTEM PRIVATE "${PROJECT_SOURCE_DIR}/thirdparty")
target_compile_definitions(TajsEngine PRIVATE TAJS_BUILD_CONFIGURATION="$<CONFIG>")
tajs_configure_build_identity(TajsEngine)
tajs_profiler_runtime(TajsEngine)
if(MSVC)
    target_compile_options(TajsEngine PRIVATE /W4 /permissive-)
endif()

tajs_graphics_runtime(TajsGraphicsRuntime TajsEngine)
add_dependencies(TajsEngine TajsGraphicsRuntime)
tajs_fsr_runtime(TajsFsrRuntime TajsEngine)
add_dependencies(TajsEngine TajsFsrRuntime)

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
configure_file(thirdparty/ufbx/LICENSE "${CMAKE_CURRENT_BINARY_DIR}/generated/ufbx.LICENSE.txt" COPYONLY)
set(viewer_assets
    "${CMAKE_CURRENT_BINARY_DIR}/generated/cgltf.LICENSE.txt"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/nlohmann-json.LICENSE.txt"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/ufbx.LICENSE.txt"
    "${shader_notices}"
)

foreach(notice IN ITEMS
    "meshoptimizer/LICENSE.md"
    "draco/LICENSE"
    "basis_universal/LICENSE"
    "basis_universal/zstd/LICENSE"
    "libwebp/COPYING"
    "libwebp/PATENTS"
    "tinyexr/LICENSE"
    "tinyexr/LICENSE-APACHE-2.0.txt"
    "tinyexr/NOTICE"
    "pbrt_spectra/LICENSE.txt")
    string(REPLACE "/" "-" notice_name "${notice}")
    configure_file("thirdparty/${notice}" "${CMAKE_CURRENT_BINARY_DIR}/generated/${notice_name}.txt" COPYONLY)
    list(APPEND viewer_assets "${CMAKE_CURRENT_BINARY_DIR}/generated/${notice_name}.txt")
endforeach()

function(tajs_shader source entry stage)
    set(variant "")
    set(shader_defines "")
    if("${ARGN}" STREQUAL "BINDLESS")
        set(variant "-bindless")
        set(shader_defines "-DTAJS_DIRECT_MATERIAL_BINDINGS=1")
    elseif("${ARGN}" STREQUAL "WAVE")
        set(variant "-wave")
        set(shader_defines "-DTAJS_WAVE_CULLING=1")
    elseif(ARGN)
        set(variant "-extended")
        set(shader_defines "-DTAJS_EXTENDED_MATERIAL_BINDINGS=1")
    endif()
    if(entry MATCHES "Counters$")
        list(APPEND shader_defines "-DTAJS_RAY_DIAGNOSTICS=1")
    endif()
    set(output "${CMAKE_CURRENT_BINARY_DIR}/shaders/${entry}${variant}.dxil")
    set(reflection_args)
    set(reflection_byproducts)
    if(TAJS_SLANG_REFLECTION)
        set(reflection_args -reflection-json "${output}.json")
        set(reflection_byproducts BYPRODUCTS "${output}.json")
    endif()
    add_custom_command(OUTPUT "${output}"
        ${reflection_byproducts}
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/shaders"
        COMMAND "${TAJS_SLANG_COMPILER}" "${source}" -I "${shader_renderer_dir}"
            -dxc-path "${TAJS_DXC_LIBRARY_DIR}"
            -entry "${entry}" -stage "${stage}" -target dxil -profile "${TAJS_SHADER_PROFILE}"
            ${shader_defines} -matrix-layout-row-major -fp-mode precise
            "-O${tajs_slang_optimization}" "-g${tajs_slang_debug_info}" ${reflection_args}
            -depfile "${output}.d" -o "${output}"
        DEPENDS "${source}" "${TAJS_SLANG_COMPILER}" "${TAJS_DXC_LIBRARY_DIR}/dxcompiler.dll"
        DEPFILE "${output}.d"
        VERBATIM
    )
    list(APPEND viewer_assets "${output}")
    if(NOT ARGN AND entry MATCHES "^(ShadowCoverage|HardVisibility|FilteredVisibility|SoftVisibility|RayVisibility|RayAmbientOcclusion|UpdateDiffuseProbes|SurfaceProducts|SurfaceProductsShared|TracePrimary|ShadePrimary|PrimaryVisibility|PrimaryMaterial|MaterialPreview|HybridReflections|TraceReference|TraceReferenceOpaque|TraceReferenceCounters|TraceReferenceOpaqueCounters|Shade|ShadeViewLayer|ViewLayerDepth|VisibilityIdentity|VisibilityDepth|ResolveVisibility|ResolveVisibilityShared|ShadeVisibility)$")
        tajs_shader("${source}" "${entry}" "${stage}" EXTENDED)
        tajs_shader("${source}" "${entry}" "${stage}" BINDLESS)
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
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/indirect/diffuse_probes.slang" ProbeUpdateVertex vertex)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/indirect/screen_reflections.slang" ScreenReflections fragment)
tajs_shader("${shader_frame_dir}/surface.slang" SurfaceVertex vertex)
tajs_shader("${shader_frame_dir}/surface.slang" SurfaceProducts fragment)
tajs_shader("${shader_frame_dir}/surface.slang" SurfaceProductsShared fragment)
tajs_shader("${shader_frame_dir}/software-primary.slang" TracePrimary fragment)
tajs_shader("${shader_frame_dir}/primary-lighting.slang" ShadePrimary fragment)
tajs_shader("${shader_frame_dir}/primary-visibility.slang" PrimaryVisibility fragment)
tajs_shader("${shader_frame_dir}/primary-material.slang" PrimaryMaterial fragment)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/visibility/frustum_culling.slang" CullInstances compute)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/visibility/frustum_culling.slang" CullInstances compute WAVE)
set(visibility_source "${shader_renderer_dir}/visibility/visibility-buffer.slang")
tajs_shader("${visibility_source}" VisibilityVertex vertex)
tajs_shader("${visibility_source}" VisibilityIdentity fragment)
tajs_shader("${visibility_source}" VisibilityDepth fragment)
set(visibility_resolve_source "${shader_renderer_dir}/visibility/visibility-resolve.slang")
tajs_shader("${visibility_resolve_source}" ResolveVisibility fragment)
tajs_shader("${visibility_resolve_source}" ResolveVisibilityShared fragment)
tajs_shader("${shader_renderer_dir}/visibility/visibility-lighting.slang" ShadeVisibility fragment)
tajs_shader("${shader_renderer_dir}/visibility/depth-pyramid.slang" CopyCameraDepth compute)
tajs_shader("${shader_renderer_dir}/visibility/depth-pyramid.slang" ReduceCameraDepth compute)
tajs_shader("${shader_frame_dir}/material_preview.slang" MaterialPreview fragment)
tajs_shader("${shader_frame_dir}/sky_preview.slang" SkyPreview fragment)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/indirect/hybrid_reflections.slang" HybridReflections fragment)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/reconstruction/temporal_resolve.slang" TemporalResolve fragment)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/reconstruction/path-denoise.slang" DenoisePath fragment)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/transport/path_reference.slang" TraceReference fragment)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/transport/path_reference.slang" TraceReferenceOpaque fragment)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/transport/path_reference.slang" TraceReferenceCounters fragment)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/transport/path_reference.slang" TraceReferenceOpaqueCounters fragment)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/ray_counter_diagnostics.slang" ValidateRayCounters compute)
tajs_shader("${shader_frame_dir}/lighting.slang" ViewVertex vertex)
tajs_shader("${shader_frame_dir}/lighting.slang" Shade fragment)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/reconstruction/fsr-inputs.slang" PrepareFsrInputs compute)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/descriptor_publication.slang" DescriptorPublication compute)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/texture_sampling.slang" TextureSampling compute)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/texture_sampling.slang" TextureSampling compute BINDLESS)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/volume_sampling.slang" VolumeSampling compute)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/pbrt_transport.slang" PbrtTransportMath compute)
tajs_shader("${shader_frame_dir}/compose-radiance.slang" ComposeRadiance fragment)
tajs_shader("${shader_frame_dir}/view-layers.slang" ShadeViewLayer fragment)
tajs_shader("${shader_frame_dir}/view-layers.slang" ViewLayerDepth fragment)
tajs_shader("${shader_frame_dir}/preview.slang" PreviewVertex vertex)
tajs_shader("${shader_frame_dir}/preview.slang" PreviewPixel fragment)
tajs_shader("${shader_frame_dir}/outline.slang" OutlineVertex vertex)
tajs_shader("${shader_frame_dir}/outline.slang" OutlinePixel fragment)
tajs_shader("${shader_frame_dir}/viewport_overlay.slang" OverlayVertex vertex)
tajs_shader("${shader_frame_dir}/viewport_overlay.slang" OverlayPixel fragment)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/ui/composite.slang" UiCompositeVertex vertex)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/ui/composite.slang" UiCompositePixel fragment)

include(CTest)

add_custom_target(TajsEngineAssets
    COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:TajsEngine>/assets"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${viewer_assets} "$<TARGET_FILE_DIR:TajsEngine>/assets"
    DEPENDS ${viewer_assets}
    VERBATIM
)
add_dependencies(TajsEngine TajsEngineAssets)

add_custom_target(TajsImportTools
    COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:TajsEngine>/tools/import"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${PROJECT_SOURCE_DIR}/tools/import/blender_bridge.py" "$<TARGET_FILE_DIR:TajsEngine>/tools/import/blender_bridge.py"
    VERBATIM)
add_dependencies(TajsEngine TajsImportTools)
install(FILES tools/import/blender_bridge.py DESTINATION tools/import)

install(TARGETS TajsEngine RUNTIME DESTINATION .)

add_executable(TajsGpuCounters tools/profiling/gpu_counter_worker.cpp)
target_link_libraries(TajsGpuCounters PRIVATE Tajs::Engine)
target_include_directories(TajsGpuCounters SYSTEM PRIVATE "${PROJECT_SOURCE_DIR}/thirdparty")
add_dependencies(TajsGpuCounters TajsEngineAssets TajsGraphicsRuntime TajsFsrRuntime)
tajs_profiler_runtime(TajsGpuCounters)
install(TARGETS TajsGpuCounters RUNTIME DESTINATION .)
install(FILES tools/profiling/diagnostics_tools.py tools/profiling/regression.py tools/profiling/analyze_capture.py
    tools/profiling/overhead_study.py tools/profiling/workloads.json DESTINATION tools/profiling)

add_executable(TajsDiagnostics tools/profiling/session.cpp)
target_link_libraries(TajsDiagnostics PRIVATE Tajs::Engine)
target_include_directories(TajsDiagnostics SYSTEM PRIVATE "${PROJECT_SOURCE_DIR}/thirdparty")
tajs_profiler_runtime(TajsDiagnostics)
install(TARGETS TajsDiagnostics RUNTIME DESTINATION .)

add_executable(TajsDiagnosticsProbe tools/profiling/diagnostics_probe.cpp)
target_link_libraries(TajsDiagnosticsProbe PRIVATE Tajs::Engine)
tajs_profiler_runtime(TajsDiagnosticsProbe)

add_executable(TajsProcessDump tools/profiling/process_dump.cpp)
target_link_libraries(TajsProcessDump PRIVATE Tajs::Engine)
target_include_directories(TajsProcessDump SYSTEM PRIVATE "${PROJECT_SOURCE_DIR}/thirdparty")
tajs_profiler_runtime(TajsProcessDump)
install(TARGETS TajsProcessDump RUNTIME DESTINATION .)
install(FILES ${viewer_assets} DESTINATION assets)
install(FILES "${TAJS_AGILITY_RUNTIME_DIR}/D3D12Core.dll" DESTINATION D3D12)
install(FILES "${TAJS_AGILITY_ROOT}/LICENSE.txt" DESTINATION D3D12 RENAME Agility.LICENSE.txt)
install(FILES "${TAJS_AGILITY_ROOT}/LICENSE-CODE.txt" DESTINATION D3D12 RENAME Agility.LICENSE-CODE.txt)

if(BUILD_TESTING)
    add_subdirectory(tests)
endif()

# Coverage is applied explicitly to first-party targets only.
tajs_coverage_target(tajs_engine)
tajs_coverage_target(tajs_capture)
get_property(tajs_root_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(target IN LISTS tajs_root_targets)
    get_target_property(kind "${target}" TYPE)
    if(kind STREQUAL "EXECUTABLE")
        tajs_coverage_target("${target}")
    endif()
endforeach()
if(BUILD_TESTING)
    get_property(tajs_test_targets DIRECTORY tests PROPERTY BUILDSYSTEM_TARGETS)
    foreach(target IN LISTS tajs_test_targets)
        tajs_coverage_target("${target}")
    endforeach()
endif()
tajs_coverage_finish()

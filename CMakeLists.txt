cmake_minimum_required(VERSION 4.4)
set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT Embedded CACHE STRING "MSVC ABI object debug information format")
project(TajsEngine LANGUAGES C CXX)

add_library(tajs_ecs INTERFACE)
add_library(Tajs::ECS ALIAS tajs_ecs)
target_compile_features(tajs_ecs INTERFACE cxx_std_23)
target_include_directories(tajs_ecs INTERFACE "${PROJECT_SOURCE_DIR}")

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

set(tajs_default_testing ON)
if(CMAKE_BUILD_TYPE STREQUAL "Release")
    set(tajs_default_testing OFF)
endif()
option(BUILD_TESTING "Compile and register TajsEngine tests" "${tajs_default_testing}")

include(cmake/TajsToolchain.cmake)
include(cmake/TajsCoverage.cmake)
include(cmake/TajsSanitizers.cmake)
include(cmake/TajsGraphicsToolchain.cmake)
include(cmake/TajsFsr.cmake)
include(cmake/asset_codecs.cmake)
include(cmake/TajsDiagnostics.cmake)
include(cmake/TajsProfilerAdapters.cmake)

add_subdirectory(engine)

add_library(tajs_capture STATIC
    tools/capture/capture.cpp
    tools/capture/capture_report.cpp
    tools/capture/experiment.cpp
    tools/capture/experiment_inputs.cpp
    tools/capture/experiment_comparison.cpp
)
target_include_directories(tajs_capture SYSTEM PRIVATE "${PROJECT_SOURCE_DIR}/thirdparty")
add_library(Tajs::Capture ALIAS tajs_capture)
tajs_configure_build_identity(tajs_capture)
target_compile_definitions(tajs_capture PRIVATE TAJS_BUILD_CONFIGURATION="$<CONFIG>")
target_link_libraries(tajs_capture PUBLIC Tajs::Engine)
if(MSVC)
    target_compile_options(tajs_capture PRIVATE /W4 /permissive-)
endif()

add_library(tajs_runtime_host STATIC application/play_audio.cpp application/play_hud.cpp application/play_runtime.cpp application/play_window.cpp application/runtime_paths.cpp)
target_link_libraries(tajs_runtime_host PUBLIC Tajs::Engine)
add_executable(TajsPlayer application/player_main.cpp application/tajsengine.manifest)
target_link_libraries(TajsPlayer PRIVATE tajs_runtime_host)
tajs_profiler_runtime(TajsPlayer)
if(MSVC)
    target_compile_options(tajs_runtime_host PRIVATE /W4 /permissive-)
    target_compile_options(TajsPlayer PRIVATE /W4 /permissive-)
endif()

add_executable(TajsEngine
    application/main.cpp
    application/storage.cpp
    application/launch.cpp
    application/project_launcher.cpp
    application/ui_gallery.cpp
    application/options.cpp
    application/experiment.cpp
    application/project_commands.cpp
    application/diagnostics.cpp
    application/session_tool.cpp
    application/diagnostics_probe.cpp
    application/gltf_runtime_probe.cpp
    application/gltf_render_probe.cpp
    application/ecs_benchmark.cpp
    editor/editor_windows.cpp
    editor/native_ui_host.cpp
    editor/window_chrome.cpp
    editor/asset_document_preview.cpp
    editor/asset_import.cpp
    editor/asset_preview_source.cpp
    editor/asset_thumbnails.cpp
    editor/content_browser.cpp
    editor/editor.cpp
    editor/editor_commands.cpp
    editor/editor_project.cpp
    editor/editor_world.cpp
    editor/level_transform.cpp
    editor/scene_viewport.cpp
    editor/viewport_camera.cpp
    editor/navigation_job.cpp
    editor/recent_projects.cpp
    editor/editor_shortcuts.cpp
    editor/render_preferences.cpp
    editor/distance_units.cpp
    editor/scene_tools.cpp
    editor/transform_gizmo.cpp
    application/tajsengine.manifest
    editor/ui_script.cpp
    editor/geometry_lab.cpp
    editor/ui_gallery_window.cpp
    editor/workspace.cpp
    editor/workspace_experiment.cpp
    editor/workspace_animation.cpp
    editor/workspace_assets.cpp
    editor/workspace_content.cpp
    editor/workspace_keybindings.cpp
    editor/workspace_layout.cpp
    editor/workspace_panels.cpp
    editor/workspace_play.cpp
    editor/diagnostics/diagnostics.cpp
    editor/diagnostics/retained_history.cpp
    editor/diagnostics/shader_stats.cpp
    editor/diagnostics/viewport_timeline.cpp
    editor/diagnostics/viewport_profile.cpp
    editor/diagnostics/viewport_gpa.cpp
    editor/diagnostics/diagnostics_panel.cpp
)
target_link_libraries(TajsEngine PRIVATE Tajs::Capture tajs_runtime_host)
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
    "${PROJECT_SOURCE_DIR}/tools/capture/experiment.html"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/cgltf.LICENSE.txt"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/nlohmann-json.LICENSE.txt"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/ufbx.LICENSE.txt"
    "${shader_notices}"
)

foreach(notice IN ITEMS
    "recastnavigation/License.txt"
    "enkiTS/License.txt"
    "D3D12MA/LICENSE.txt"
    "DirectXTex/LICENSE"
    "mikktspace/LICENSE.txt"
    "meshoptimizer/LICENSE.md"
    "draco/LICENSE"
    "basis_universal/LICENSE"
    "basis_universal/zstd/LICENSE"
    "libwebp/COPYING"
    "libwebp/PATENTS"
    "tinyexr/LICENSE"
    "tinyexr/LICENSE-APACHE-2.0.txt"
    "tinyexr/NOTICE"
    "pbrt_spectra/LICENSE.txt"
    "jolt/LICENSE")
    string(REPLACE "/" "-" notice_name "${notice}")
    configure_file("thirdparty/${notice}" "${CMAKE_CURRENT_BINARY_DIR}/generated/${notice_name}.txt" COPYONLY)
    list(APPEND viewer_assets "${CMAKE_CURRENT_BINARY_DIR}/generated/${notice_name}.txt")
endforeach()

function(tajs_shader source entry stage)
    set(variant "")
    set(shader_defines "")
    # Keep the distribution experiment out of ordinary shaders. Expand
    # only entry points that read a mapped primary normal.
    if("NORMAL_COMPARISON" IN_LIST ARGN)
        set(variant "-normal-filter")
        list(APPEND shader_defines "-DTAJS_NORMAL_COMPARISON=1")
        if(entry MATCHES "^ShadeVisibility(ScreenDiffuse)?$")
            list(APPEND shader_defines "-DTAJS_CONNECTED_RELIEF=1")
        endif()
    elseif(ARGC EQUAL 3 OR "${ARGN}" STREQUAL "PROJECT_SOURCES")
        if(entry MATCHES "^(ShadeVisibility(ScreenDiffuse|Compact)?|ShadePrimary(ScreenDiffuse)?|ResolveOpaqueMaterial|TracePrimary)$")
            tajs_shader("${source}" "${entry}" "${stage}" ${ARGN} NORMAL_COMPARISON)
        elseif(entry STREQUAL "ResolveVisibility")
            math(EXPR needs_normal "${guide_mask} & 1")
            if(needs_normal)
                tajs_shader("${source}" "${entry}" "${stage}" NORMAL_COMPARISON)
            endif()
        endif()
    endif()
    if("WAVE" IN_LIST ARGN)
        set(variant "-wave")
        set(shader_defines "-DTAJS_WAVE_CULLING=1")
    endif()
    # Pack only the guide attachments consumed by this frame. Slang eliminates
    # unused fields of raster_guides, including texture reads and motion math.
    if(entry STREQUAL "ResolveVisibility")
        set(slot 0)
        set(bit 1)
        foreach(guide NORMAL GEOMETRY MOTION ID)
            math(EXPR enabled "${guide_mask} & ${bit}")
            if(enabled)
                list(APPEND shader_defines "-DTAJS_GUIDE_${guide}=SV_Target${slot}")
                math(EXPR slot "${slot} + 1")
            endif()
            math(EXPR bit "${bit} * 2")
        endforeach()
        string(PREPEND variant "-${guide_mask}")
    endif()
    # Only these packet kernels set the per-thread column of the shared mask stack.
    if(entry MATCHES "^(PathTraverse|PathShadow|PathMeshLight)$")
        list(APPEND shader_defines "-DTAJS_SHARED_RAY_MASKS=1")
    endif()
    if("NO_MESH_PROPOSALS" IN_LIST ARGN)
        string(APPEND variant "-no-mesh-proposals")
        list(APPEND shader_defines "-DTAJS_NO_MESH_PROPOSALS=1")
    endif()
    # Each atlas uses one mesh traversal setting. Keep
    # their compressed sibling loop separate from stackless / Wide4 traversal.
    if("COMPRESSED8" IN_LIST ARGN)
        string(PREPEND variant "-compressed8")
        list(APPEND shader_defines "-DTAJS_COMPRESSED8_PATH=1")
    # Instrumented paths share the general walk, which also handles BVH8.
    elseif((entry MATCHES "^TraceReference" AND NOT entry MATCHES "Counters$") OR entry STREQUAL "VisibilityLocalShadowMask" OR
           (entry MATCHES "^(ShadePrimary|ShadeViewLayer|RayVisibility|PrimaryVisibility|RayAmbientOcclusion|RayTracedReflections)$" AND
            NOT "NO_LOCAL_RAYS" IN_LIST ARGN AND NOT "RECEIVER" IN_LIST ARGN AND NOT "SECONDARY" IN_LIST ARGN))
        tajs_shader("${source}" "${entry}" "${stage}" ${ARGN} COMPRESSED8)
    endif()
    if("SECONDARY" IN_LIST ARGN)
        string(PREPEND variant "-secondary")
        list(APPEND shader_defines "-DTAJS_SECONDARY_HITS=1")
    elseif(NOT "COMPRESSED8" IN_LIST ARGN AND entry MATCHES "^(UpdateDiffuseProbes|RayTracedReflections)$")
        tajs_shader("${source}" "${entry}" "${stage}" ${ARGN} SECONDARY)
    endif()
    # Local shadow traversal carries a private ray stack even when a runtime
    # switch prevents every query. Strip it from receivers without that input.
    if("NO_LOCAL_RAYS" IN_LIST ARGN)
        string(PREPEND variant "-no-local-rays")
        list(APPEND shader_defines "-DTAJS_NO_LOCAL_SHADOW_RAYS=1")
    elseif(NOT "COMPRESSED8" IN_LIST ARGN AND NOT "RECEIVER" IN_LIST ARGN AND NOT "DIFFUSE_ONLY" IN_LIST ARGN AND NOT "SPECULAR_ONLY" IN_LIST ARGN AND NOT "REFLECTION_SOURCE" IN_LIST ARGN AND
           entry MATCHES "^(ShadeViewLayer|Shade(Primary|Visibility)?(ScreenDiffuse)?)$")
        tajs_shader("${source}" "${entry}" "${stage}" ${ARGN} NO_LOCAL_RAYS)
    endif()
    # The source mesh walk is independent of the full scene traversal.
    # Projected map resolve needs the former even with NO_LOCAL_RAYS.
    if("PROJECT_SOURCES" IN_LIST ARGN)
        string(PREPEND variant "-projected")
        list(APPEND shader_defines "-DTAJS_PROJECT_SHADOW_RECEIVER=1")
    endif()
    if("RECEIVER" IN_LIST ARGN)
        string(PREPEND variant "-receiver")
        list(APPEND shader_defines "-DTAJS_SHADOW_RECEIVER=1")
    elseif(NOT "NORMAL_COMPARISON" IN_LIST ARGN AND NOT "COMPRESSED8" IN_LIST ARGN AND NOT "PROJECT_SOURCES" IN_LIST ARGN AND NOT "NO_LOCAL_RAYS" IN_LIST ARGN AND NOT "DIFFUSE_ONLY" IN_LIST ARGN AND NOT "SPECULAR_ONLY" IN_LIST ARGN AND NOT "REFLECTION_SOURCE" IN_LIST ARGN AND
           entry MATCHES "^(ResolveMapVisibility|RayVisibility|PrimaryVisibility|ShadeVisibility(ScreenDiffuse)?)$")
        tajs_shader("${source}" "${entry}" "${stage}" ${ARGN} RECEIVER)
    endif()
    # Give each admitted set a compact shader output signature. Diffuse
    # exports two targets and specular exports one. Screen reflections can
    # additionally need a separate source when visible emission is disabled.
    if("DIFFUSE_ONLY" IN_LIST ARGN)
        string(PREPEND variant "-diffuse")
        list(APPEND shader_defines "-DTAJS_DIFFUSE_ONLY=1")
    elseif("SPECULAR_ONLY" IN_LIST ARGN)
        string(PREPEND variant "-specular")
        list(APPEND shader_defines "-DTAJS_SPECULAR_ONLY=1")
    elseif(NOT "REFLECTION_SOURCE" IN_LIST ARGN AND entry MATCHES "^Shade(Primary|Visibility)?ScreenDiffuse$")
        tajs_shader("${source}" "${entry}" "${stage}" ${ARGN} DIFFUSE_ONLY)
        tajs_shader("${source}" "${entry}" "${stage}" ${ARGN} SPECULAR_ONLY)
        tajs_shader("${source}" "${entry}" "${stage}" ${ARGN} REFLECTION_SOURCE)
        tajs_shader("${source}" "${entry}" "${stage}" ${ARGN} SPECULAR_ONLY REFLECTION_SOURCE)
    endif()
    if("REFLECTION_SOURCE" IN_LIST ARGN)
        string(PREPEND variant "-source")
        list(APPEND shader_defines "-DTAJS_REFLECTION_SOURCE=1")
    endif()
    if(entry MATCHES "^TraceReferenceAllHits")
        list(APPEND shader_defines "-DTAJS_ALL_HIT_LIGHTS=1")
    endif()
    if("INSPECT_PATH" IN_LIST ARGN)
        string(APPEND variant "-inspect")
        list(APPEND shader_defines "-DTAJS_INSPECT_PATH=1")
    endif()
    if(entry MATCHES "Counters$")
        list(APPEND shader_defines "-DTAJS_RAY_DIAGNOSTICS=1")
    endif()
    if(entry STREQUAL "PrimaryMaterial")
        list(APPEND shader_defines "-DTAJS_PRIMARY_PREVIEW=1")
    endif()
    if(entry STREQUAL "ShadeVisibilityCompact")
        list(APPEND shader_defines "-DTAJS_COMPACT_MATERIAL=1" "-DTAJS_NO_LOCAL_SHADOW_RAYS=1")
    endif()
    set(stride_check)
    set(stride_dependencies)
    if(entry MATCHES "^(ResolveOpaqueMaterial|ShadeResolvedMaterial)$")
        list(APPEND shader_defines "-DTAJS_SPLIT_MATERIAL=1" "-DTAJS_NO_LOCAL_SHADOW_RAYS=1")
        set(stride_dependencies "${CMAKE_CURRENT_SOURCE_DIR}/cmake/CheckMaterialStride.cmake"
            "${shader_frame_dir}/frame_layout.h" "${TAJS_DXC_LIBRARY_DIR}/dxc.exe")
        set(layout_probe "${CMAKE_CURRENT_BINARY_DIR}/shaders/${entry}${variant}.layout")
        set(stride_check COMMAND "${TAJS_SLANG_COMPILER}" "${source}" -I "${shader_renderer_dir}"
            -dxc-path "${TAJS_DXC_LIBRARY_DIR}" -entry CheckMaterialLayout -stage fragment -target dxil
            -profile "${TAJS_SHADER_PROFILE}" ${shader_defines} -DTAJS_CHECK_MATERIAL_STRIDE=1
            -matrix-layout-row-major "-O${tajs_slang_optimization}" -o "${layout_probe}"
            COMMAND "${CMAKE_COMMAND}" "-DDXC=${TAJS_DXC_LIBRARY_DIR}/dxc.exe"
            "-DSHADER=${layout_probe}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/CheckMaterialStride.cmake")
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
        ${stride_check}
        DEPENDS ${stride_dependencies} "${source}" "${TAJS_SLANG_COMPILER}" "${TAJS_DXC_LIBRARY_DIR}/dxcompiler.dll"
        DEPFILE "${output}.d"
        VERBATIM
    )
    list(APPEND viewer_assets "${output}")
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
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/transport/ray_shadow.slang" RayVisibility fragment PROJECT_SOURCES)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/transport/ray_shadow.slang" RayVisibilityCounters fragment)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/transport/ray_shadow.slang" RayVisibilityCounters fragment PROJECT_SOURCES)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/indirect/ambient_occlusion.slang" AmbientOcclusion fragment)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/indirect/ray_ambient_occlusion.slang" RayAmbientOcclusion fragment)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/indirect/ray_ambient_occlusion.slang" RayAmbientOcclusionCounters fragment)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/indirect/diffuse_probes.slang" UpdateDiffuseProbes fragment)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/indirect/diffuse_probes.slang" ProbeUpdateVertex vertex)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/indirect/screen_reflections.slang" ScreenReflections fragment)
tajs_shader("${shader_frame_dir}/surface.slang" SurfaceVertex vertex)
tajs_shader("${shader_frame_dir}/surface.slang" SurfaceProducts fragment)
tajs_shader("${shader_frame_dir}/surface.slang" SurfaceProductsShared fragment)
tajs_shader("${shader_frame_dir}/software-primary.slang" TracePrimary fragment)
tajs_shader("${shader_frame_dir}/primary-lighting.slang" ShadePrimary fragment)
tajs_shader("${shader_frame_dir}/primary-lighting.slang" ShadePrimaryScreenDiffuse fragment)
tajs_shader("${shader_frame_dir}/primary-visibility.slang" PrimaryVisibility fragment)
tajs_shader("${shader_frame_dir}/material_preview.slang" PrimaryMaterial fragment)
tajs_shader("${shader_frame_dir}/material_preview.slang" VisibilityMaterial fragment)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/visibility/frustum_culling.slang" CullInstances compute)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/visibility/frustum_culling.slang" CullInstances compute WAVE)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/geometry/page_requests.slang" RequestMeshPages compute)
set(visibility_source "${shader_renderer_dir}/visibility/visibility-buffer.slang")
tajs_shader("${visibility_source}" VisibilityVertex vertex)
tajs_shader("${visibility_source}" VisibilityIdentity fragment)
tajs_shader("${visibility_source}" VisibilityDepth fragment)
tajs_shader("${shader_renderer_dir}/visibility/visibility-shadow.slang" ResolveMapVisibility fragment)
tajs_shader("${shader_renderer_dir}/visibility/visibility-shadow.slang" ResolveMapVisibility fragment PROJECT_SOURCES)
set(visibility_resolve_source "${shader_renderer_dir}/visibility/visibility-resolve.slang")
foreach(guide_mask RANGE 1 15)
    tajs_shader("${visibility_resolve_source}" ResolveVisibility fragment)
endforeach()
tajs_shader("${visibility_resolve_source}" ResolveVisibilityShared fragment)
tajs_shader("${shader_renderer_dir}/visibility/visibility-lighting.slang" ResolveOpaqueMaterial fragment)
tajs_shader("${shader_renderer_dir}/visibility/visibility-lighting.slang" ShadeResolvedMaterial fragment)
tajs_shader("${shader_renderer_dir}/visibility/visibility-lighting.slang" ShadeVisibilityCompact fragment)
tajs_shader("${shader_renderer_dir}/visibility/visibility-lighting.slang" ShadeVisibility fragment)
tajs_shader("${shader_renderer_dir}/visibility/visibility-lighting.slang" ShadeVisibilityScreenDiffuse fragment)
foreach(receiver IN ITEMS ShadeResolvedMaterial ShadeVisibilityCompact ShadeVisibility ShadeVisibilityScreenDiffuse)
    tajs_shader("${shader_renderer_dir}/visibility/visibility-lighting.slang" ${receiver} fragment PROJECT_SOURCES)
endforeach()
tajs_shader("${shader_renderer_dir}/transport/gpu_bvh.slang" BuildGpuBvh compute)
tajs_shader("${shader_renderer_dir}/transport/gpu_bvh.slang" BuildPartitionedBvh compute)
tajs_shader("${shader_renderer_dir}/transport/gpu_bvh.slang" BuildCompressedBvh compute)
tajs_shader("${shader_renderer_dir}/geometry/morph.slang" MorphPositions compute)
tajs_shader("${shader_renderer_dir}/geometry/morph.slang" MorphBounds compute)
tajs_shader("${shader_renderer_dir}/geometry/morph.slang" TransformMorphBounds compute)
tajs_shader("${shader_renderer_dir}/geometry/particle-instances.slang" GenerateParticleInstances compute)
tajs_shader("${shader_renderer_dir}/geometry/particle-instances.slang" ParticleSurfaceHistory compute)
tajs_shader("${shader_renderer_dir}/visibility/depth-pyramid.slang" BuildCameraDepthBase compute)
tajs_shader("${shader_renderer_dir}/visibility/depth-pyramid.slang" ReduceCameraDepth compute)
tajs_shader("${shader_frame_dir}/material_preview.slang" MaterialPreview fragment)
tajs_shader("${shader_frame_dir}/sky_preview.slang" SkyPreview fragment)
foreach(entry SkyTransmittance SkyMultipleScattering SkyRadiance SkyFilter)
    tajs_shader("${shader_frame_dir}/gpu_atmosphere.slang" ${entry} fragment)
endforeach()
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/indirect/ray_traced_reflections.slang" RayTracedReflections fragment)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/indirect/ray_traced_reflections.slang" RayTracedReflectionsCounters fragment)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/reconstruction/temporal_resolve.slang" TemporalResolve fragment)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/reconstruction/path-denoise.slang" DenoisePath fragment)
foreach(kernel IN ITEMS PathGenerate PathAdvance PathTraverse PathShade PathShadow PathMeshLight PathContinue PathAccumulate)
    tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/transport/path_reference.slang" ${kernel} compute COMPRESSED8)
endforeach()
foreach(kernel IN ITEMS PathShade PathShadow PathMeshLight PathContinue PathAccumulate)
    tajs_shader("${shader_renderer_dir}/transport/path_reference.slang" ${kernel} compute COMPRESSED8 INSPECT_PATH)
endforeach()
foreach(kernel IN ITEMS TraceReference TraceReferenceOpaque TraceReferenceThin TraceReferenceAllHits)
    tajs_shader("${shader_renderer_dir}/transport/path_reference.slang" ${kernel} compute INSPECT_PATH)
endforeach()
tajs_shader("${shader_renderer_dir}/transport/path_reference.slang" TraceReferenceOpaque compute COMPRESSED8 NO_MESH_PROPOSALS INSPECT_PATH)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/transport/path_reference.slang" TraceReference compute)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/emitters/receiver-lights.slang" BuildReceiverLights fragment)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/transport/path_reference.slang" TraceReferenceAllHits compute)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/transport/path_reference.slang" TraceReferenceAllHitsCounters compute)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/transport/path_reference.slang" TraceReferenceOpaque compute)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/transport/path_reference.slang" TraceReferenceOpaque compute COMPRESSED8 NO_MESH_PROPOSALS)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/transport/path_reference.slang" TraceReferenceThin compute)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/transport/path_reference.slang" TraceReferenceCounters compute)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/transport/path_reference.slang" TraceReferenceOpaqueCounters compute)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/transport/path_reference.slang" TraceReferenceThinCounters compute)
tajs_shader("${shader_frame_dir}/local-shadow-mask.slang" VisibilityLocalShadowMask fragment)
tajs_shader("${shader_frame_dir}/local-shadow-mask.slang" VisibilityLocalShadowMask fragment PROJECT_SOURCES)
tajs_shader("${shader_frame_dir}/lighting.slang" ViewVertex vertex)
tajs_shader("${shader_frame_dir}/lighting.slang" Shade fragment)
tajs_shader("${shader_frame_dir}/lighting.slang" ShadeScreenDiffuse fragment)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/reconstruction/fsr-inputs.slang" PrepareFsrInputs compute)
tajs_shader("${shader_frame_dir}/compose-radiance.slang" ComposeRadiance fragment)
tajs_shader("${shader_frame_dir}/compose-radiance.slang" ComposeScreenDiffuse fragment)
tajs_shader("${shader_frame_dir}/view-layers.slang" ShadeViewLayer fragment)
tajs_shader("${shader_frame_dir}/view-layers.slang" ViewLayerDepth fragment)
tajs_shader("${shader_frame_dir}/preview.slang" PreviewVertex vertex)
tajs_shader("${shader_frame_dir}/preview.slang" PreviewPixel fragment)
tajs_shader("${shader_renderer_dir}/postprocess/eye-adaptation.slang" MeterLuminance compute)
tajs_shader("${shader_renderer_dir}/postprocess/eye-adaptation.slang" AdaptLuminance compute)
tajs_shader("${shader_frame_dir}/outline.slang" OutlineVertex vertex)
tajs_shader("${shader_frame_dir}/outline.slang" OutlinePixel fragment)
tajs_shader("${shader_frame_dir}/viewport_overlay.slang" OverlayVertex vertex)
tajs_shader("${shader_frame_dir}/viewport_overlay.slang" OverlayPixel fragment)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/ui/composite.slang" UiCompositeVertex vertex)
tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/engine/ui/composite.slang" UiCompositePixel fragment)

include(CTest)
if(BUILD_TESTING)
    tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/ray_counter_diagnostics.slang" ValidateRayCounters compute)
    tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/gpu_bvh.slang" ValidateGpuBvh compute)
    foreach(layout IN ITEMS Binary Native Fixed Direction Batch Both Reset Queue Tile Bin Steal)
        tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/ray_layout_comparison.slang" ValidateLayout${layout} compute)
    endforeach()
    tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/cloth_solver.slang" ClothSolver compute)
    tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/ray_traversal.slang" ValidateRayTraversal compute)
    foreach(mode IN ITEMS Binary Short Stackless Wide Sorted)
        foreach(policy IN ITEMS Closest Shadow)
            tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/ray_traversal.slang" "ValidateRay${mode}${policy}" compute)
        endforeach()
    endforeach()
    tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/descriptor_publication.slang" DescriptorPublication compute)
    tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/texture_sampling.slang" TextureSampling compute)
    tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/volume_sampling.slang" VolumeSampling compute)
    tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/pbrt_transport.slang" PbrtTransportMath compute)
    tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/camera_footprint.slang" CameraFootprintProbe compute)
    tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/l3_opaque.slang" L3Opaque compute)
    tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/l3_opaque.slang" L3MappedHorizon compute)
    tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/l3_opaque.slang" L3MappedSampling compute)
    tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/l3_opaque.slang" L3OpeningPower compute)
    tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/l3_facets.slang" L3FacetDirections compute)
    tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/l3_facets.slang" L3FacetPower compute)
    tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/l3_facets.slang" L3FacetSampling compute)
    tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/l3_facets.slang" L3ReliefProfile compute)
    tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/l3_facets.slang" L3ReliefSquare compute)
    tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/l3_sampling.slang" L3Sampling compute)
    tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/l3_glass.slang" L3Glass compute)
    tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/l3_energy.slang" L3Energy compute)
    tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/l3_axes.slang" L3Axes compute)
    tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/l3_fiber.slang" L3Fiber compute)
    tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/l3_film.slang" L3Film compute)
    tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/l3_layers.slang" L3Layers compute)
    tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/l3_limits.slang" L3Limits compute)
    tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/l3_rough.slang" L3Rough compute)
    tajs_shader("${CMAKE_CURRENT_SOURCE_DIR}/tests/shaders/l4_incident.slang" L4Incident compute)
endif()

# Benchmark fingerprints include all staged DXIL. Retire only known engine
# variants in reused build and install trees, preserving unrelated assets.
set(shader_names)
foreach(asset IN LISTS viewer_assets)
    if(asset MATCHES "[.]dxil$")
        get_filename_component(name "${asset}" NAME)
        list(APPEND shader_names "${name}")
    endif()
endforeach()
set(prune_shaders "${CMAKE_CURRENT_BINARY_DIR}/generated/PruneShaders.cmake")
configure_file(cmake/PruneShaders.cmake.in "${prune_shaders}" @ONLY)

# Bound each copy invocation on Windows, even for long checkout paths.
set(asset_copy_commands)
list(LENGTH viewer_assets asset_count)
math(EXPR last_asset "${asset_count} - 1")
foreach(start RANGE 0 ${last_asset} 32)
    list(SUBLIST viewer_assets ${start} 32 batch)
    list(APPEND asset_copy_commands COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${batch} "$<TARGET_FILE_DIR:TajsEngine>/assets")
endforeach()
add_custom_target(TajsEngineAssets
    COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:TajsEngine>/assets"
    ${asset_copy_commands}
    COMMAND "${CMAKE_COMMAND}" "-Dshader_dir=$<TARGET_FILE_DIR:TajsEngine>/assets" -P "${prune_shaders}"
    DEPENDS ${viewer_assets}
    VERBATIM
)
add_dependencies(TajsEngine TajsEngineAssets)
add_dependencies(TajsPlayer TajsEngineAssets TajsGraphicsRuntime TajsFsrRuntime)

set(blender_import_tools
    "${PROJECT_SOURCE_DIR}/tools/import/blender_bridge.py"
    "${PROJECT_SOURCE_DIR}/tools/import/blender_stream.py"
    "${PROJECT_SOURCE_DIR}/tools/import/blender_volume.py"
    "${PROJECT_SOURCE_DIR}/tools/import/blender_shading.py")
add_custom_target(TajsImportTools
    COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:TajsEngine>/tools/import"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        ${blender_import_tools} "$<TARGET_FILE_DIR:TajsEngine>/tools/import"
    VERBATIM)
add_dependencies(TajsEngine TajsImportTools)
install(FILES ${blender_import_tools} DESTINATION tools/import)

install(TARGETS TajsEngine TajsPlayer RUNTIME DESTINATION .)

add_executable(TajsGpuCounters tools/profiling/gpu_counter_worker.cpp)
target_link_libraries(TajsGpuCounters PRIVATE Tajs::Engine)
target_include_directories(TajsGpuCounters SYSTEM PRIVATE "${PROJECT_SOURCE_DIR}/thirdparty")
add_dependencies(TajsGpuCounters TajsEngineAssets TajsGraphicsRuntime TajsFsrRuntime)
tajs_profiler_runtime(TajsGpuCounters)
install(TARGETS TajsGpuCounters RUNTIME DESTINATION .)
install(FILES tools/profiling/diagnostics_tools.py tools/profiling/regression.py tools/profiling/analyze_capture.py
    tools/profiling/overhead_study.py tools/profiling/workloads.json DESTINATION tools/profiling)

add_executable(TajsProcessDump tools/profiling/process_dump.cpp)
target_link_libraries(TajsProcessDump PRIVATE Tajs::Engine)
target_include_directories(TajsProcessDump SYSTEM PRIVATE "${PROJECT_SOURCE_DIR}/thirdparty")
tajs_profiler_runtime(TajsProcessDump)
install(TARGETS TajsProcessDump RUNTIME DESTINATION .)
install(FILES ${viewer_assets} DESTINATION assets)
install(SCRIPT "${prune_shaders}")
install(FILES "${TAJS_AGILITY_RUNTIME_DIR}/D3D12Core.dll" DESTINATION D3D12)
install(FILES "${TAJS_AGILITY_ROOT}/LICENSE.txt" DESTINATION D3D12 RENAME Agility.LICENSE.txt)
install(FILES "${TAJS_AGILITY_ROOT}/LICENSE-CODE.txt" DESTINATION D3D12 RENAME Agility.LICENSE-CODE.txt)

if(BUILD_TESTING)
    add_subdirectory(tests)
    tajs_sanitize(tajs_native_tests)
    tajs_coverage_target(tajs_native_tests)
else()
    # CMake leaves the old root test plan when reconfiguring a build with
    # BUILD_TESTING disabled. Do not expose registrations for retired binaries.
    file(REMOVE "${CMAKE_CURRENT_BINARY_DIR}/CTestTestfile.cmake")
endif()
tajs_sanitize(tajs_engine)
tajs_sanitize(tajs_capture)

# Coverage is applied explicitly to first-party targets only.
tajs_coverage_target(tajs_engine)
tajs_coverage_target(tajs_capture)
get_property(tajs_root_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(target IN LISTS tajs_root_targets)
    get_target_property(kind "${target}" TYPE)
    if(kind STREQUAL "EXECUTABLE")
        tajs_coverage_target("${target}")
        tajs_sanitize("${target}")
    endif()
endforeach()
tajs_coverage_finish()

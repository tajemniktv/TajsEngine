include(FetchContent)
FetchContent_Declare(sqlite
    URL https://www.sqlite.org/2026/sqlite-amalgamation-3530000.zip
    URL_HASH SHA256=bf3733d7c71b3ab0f6fd8a9ea0052ad87fa037d94333e14ce09878ba3492c3b0)
FetchContent_Declare(lz4
    URL https://codeload.github.com/lz4/lz4/zip/refs/tags/v1.10.0
    URL_HASH SHA256=3224b4c80f351f194984526ef396f6079bd6332dd9825c72ac0d7a37b3cdc565)
FetchContent_MakeAvailable(sqlite lz4)
install(FILES "${lz4_SOURCE_DIR}/lib/LICENSE" DESTINATION assets RENAME LZ4.LICENSE.txt)
add_library(tajs_storage_codecs STATIC "${sqlite_SOURCE_DIR}/sqlite3.c" "${lz4_SOURCE_DIR}/lib/lz4.c")
target_include_directories(tajs_storage_codecs SYSTEM PUBLIC "${sqlite_SOURCE_DIR}" "${lz4_SOURCE_DIR}/lib")
target_compile_definitions(tajs_storage_codecs PRIVATE SQLITE_OMIT_LOAD_EXTENSION SQLITE_DQS=0)
target_compile_options(tajs_storage_codecs PRIVATE /W0)

# Jolt otherwise exports _HAS_EXCEPTIONS=0 through its public target, changing the
# MSVC standard library ABI across the engine/application boundary.
set(CPP_EXCEPTIONS_ENABLED ON)
set(OVERRIDE_CXX_FLAGS OFF)
set(INTERPROCEDURAL_OPTIMIZATION OFF)
set(ENABLE_ALL_WARNINGS OFF)
set(USE_STATIC_MSVC_RUNTIME_LIBRARY OFF)
set(ENABLE_INSTALL OFF)
foreach(feature IN ITEMS SSE4_1 SSE4_2 AVX AVX2 LZCNT TZCNT F16C FMADD)
    if(TAJS_CPU_TARGET STREQUAL "zen3" AND NOT feature STREQUAL "FMADD")
        set(USE_${feature} ON)
    else()
        set(USE_${feature} OFF)
    endif()
endforeach()
add_subdirectory("${PROJECT_SOURCE_DIR}/thirdparty/jolt/Build" "${CMAKE_BINARY_DIR}/thirdparty/jolt" EXCLUDE_FROM_ALL)

add_library(tajs_ufbx STATIC "${PROJECT_SOURCE_DIR}/thirdparty/ufbx/ufbx.c")
set_source_files_properties("${PROJECT_SOURCE_DIR}/thirdparty/ufbx/ufbx.c" PROPERTIES LANGUAGE CXX)
target_compile_features(tajs_ufbx PRIVATE cxx_std_11)
set_target_properties(tajs_ufbx PROPERTIES CXX_CLANG_TIDY "" CXX_SCAN_FOR_MODULES OFF)
if(MSVC)
    target_compile_options(tajs_ufbx PRIVATE /W0)
endif()

set(vendor "${PROJECT_SOURCE_DIR}/thirdparty")
file(GLOB tex_sources CONFIGURE_DEPENDS "${vendor}/DirectXTex/*.cpp")
file(GLOB nav_sources CONFIGURE_DEPENDS
    "${vendor}/recastnavigation/Recast/Source/*.cpp"
    "${vendor}/recastnavigation/Detour/Source/*.cpp")
add_library(tajs_foundations STATIC
    ${nav_sources}
    "${vendor}/enkiTS/TaskScheduler.cpp"
    "${vendor}/D3D12MA/D3D12MemAlloc.cpp"
    "${vendor}/mikktspace/mikktspace.c"
    ${tex_sources})
target_include_directories(tajs_foundations PRIVATE
    "${vendor}/recastnavigation/Recast/Include" "${vendor}/recastnavigation/Detour/Include")
target_include_directories(tajs_foundations SYSTEM PUBLIC
    "${vendor}/enkiTS" "${vendor}/D3D12MA" "${vendor}/mikktspace" "${vendor}/DirectXTex")
target_compile_features(tajs_foundations PRIVATE cxx_std_23)
target_compile_options(tajs_foundations PRIVATE /W0)
# Three root queues and two ordered fork/join levels. Keep the enkiTS ABI
# identical in TaskScheduler.cpp and its engine consumer.
target_compile_definitions(tajs_foundations PUBLIC ENKITS_TASK_PRIORITIES_NUM=5 PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
set_target_properties(tajs_foundations PROPERTIES CXX_CLANG_TIDY "" CXX_SCAN_FOR_MODULES OFF)

add_library(tajs_engine STATIC
        scene/recast_navigation.cpp
        assets/tangents.cpp
        assets/geometry_staging.cpp
        core/tasks.cpp
        audio/spatial_audio.cpp
        audio/xaudio2_output.cpp
        assets/asset_database.cpp
        assets/canonical_mesh.cpp
        assets/canonical_mesh_codec.cpp
        assets/engine_content.cpp
        assets/animation_asset.cpp
        assets/animation_codec.cpp
        assets/animation_edit.cpp
        assets/animation_retarget.cpp
        assets/derived_data.cpp
        assets/derived_data_preferences.cpp
        assets/blend.cpp
        assets/blend_stream.cpp
        assets/gltf.cpp
        assets/gltf_codecs.cpp
        assets/image_based_environment.cpp
        assets/fbx.cpp
        assets/fbx_animation.cpp
        assets/material_edit.cpp
        assets/material_graph.cpp
        assets/material_animation.cpp
        assets/mesh_deformation.cpp
        assets/absorption_spectrum.cpp
        assets/density_grid.cpp
        assets/mesh_detail.cpp
        assets/mesh_displacement.cpp
        assets/native_import.cpp
        assets/import_correspondence.cpp
        assets/import_material.cpp
        assets/obj.cpp
        assets/pbrt.cpp
        assets/pbrt_spectrum.cpp
        assets/ply.cpp
        assets/native_asset_codec.cpp
        assets/native_asset_store.cpp
        assets/primitive_mesh.cpp
        assets/procedural_sky.cpp
        assets/terrain.cpp
        assets/terrain_geometry.cpp
        assets/texture_product.cpp
        core/asset_id.cpp
        core/log.cpp
        core/settings.cpp
        core/diagnostics/diagnostics.cpp
        core/diagnostics/session.cpp
        core/diagnostics/session_export.cpp
        core/diagnostics/session_compare.cpp
        core/diagnostics/session_perfetto.cpp
        entity_graph/entity_graph.cpp
        entity_graph/native_graph.cpp
        entity_graph/native_scene_settings.cpp
        entity_graph/transforms.cpp
        graphics/commands/command_queue.cpp
        graphics/commands/copy_queue.cpp
        graphics/commands/barriers.cpp
        graphics/d3d12/device.cpp
        graphics/descriptors/descriptor_heap.cpp
        graphics/diagnostics/device_removed.cpp
        graphics/diagnostics/gpu_timestamps.cpp
        graphics/diagnostics/gpu_markers.cpp
        graphics/diagnostics/options.cpp
        graphics/diagnostics/resource_events.cpp
        graphics/diagnostics/vendor_telemetry.cpp
        graphics/diagnostics/gpu_counters.cpp
        graphics/memory/hdr_texture.cpp
        graphics/memory/static_upload.cpp
        graphics/memory/texture_upload.cpp
        graphics/presentation/swap_chain.cpp
        graphics/presentation/fsr_frame_generation.cpp
        graphics/resources/resource.cpp
        graphics/shaders/bytecode.cpp
        graphics/shaders/fsr_api.cpp
        graphics/synchronization/fence.cpp
        platform/atomic_file.cpp
        platform/mapped_file.cpp
        platform/clipboard.cpp
        platform/hdr_image.cpp
        platform/heightmap_image.cpp
        platform/exr_image.cpp
        platform/pfm_image.cpp
        platform/image.cpp
        platform/dds_image.cpp
        platform/tga_image.cpp
        platform/subprocess.cpp
        platform/texture_container.cpp
        platform/png.cpp
        assets/collision.cpp
        assets/decomposition.cpp
        physics/physics_world.cpp
        platform/system_utilization.cpp
        platform/diagnostics/clock.cpp
        platform/diagnostics/process_metrics.cpp
        platform/diagnostics/artifact_identity.cpp
        platform/diagnostics/failure_bundle.cpp
        platform/diagnostics/process_dump.cpp
        ui/windows_automation.cpp
        ui/windows_text_range.cpp
        platform/window.cpp
        platform/drag_preview.cpp
        platform/native_file_transaction.cpp
        renderer/emitters/lights.cpp
        renderer/emitters/light_tree.cpp
        renderer/emitters/mesh_lights.cpp
        renderer/transport/path_data.cpp
        renderer/frame/gpu_atmosphere.cpp
        renderer/frame/renderer.cpp
        renderer/frame/frame_plan.cpp
        renderer/frame/project_plan.cpp
        renderer/frame/settings_report.cpp
        renderer/frame/frame_pipelines.cpp
        renderer/frame/frame_targets.cpp
        renderer/diagnostics/ray_counters.cpp
        renderer/indirect/diffuse_probes.cpp
        renderer/indirect/probe_updates.cpp
        renderer/indirect/secondary_cache.cpp
        renderer/geometry/indexed_mesh.cpp
        renderer/geometry/morph.cpp
        renderer/geometry/particle_instances.cpp
        renderer/geometry/render_resources.cpp
        renderer/geometry/render_scene.cpp
        renderer/geometry/terrain_lod.cpp
        renderer/geometry/mesh_lod.cpp
        renderer/geometry/mesh_pages.cpp
        renderer/geometry/mesh_displacement.cpp
        renderer/materials/material_textures.cpp
        renderer/materials/material_mips.cpp
        renderer/postprocess/eye_adaptation.cpp
        renderer/reconstruction/view_history.cpp
        renderer/reconstruction/fsr_upscaler.cpp
        renderer/shadows/local_shadow_maps.cpp
        renderer/shadows/directional_cascades.cpp
        renderer/shadows/shadow_system.cpp
        renderer/transport/photon_caustics.cpp
        renderer/transport/gpu_bvh.cpp
        renderer/transport/ray_acceleration.cpp
        renderer/transport/ray_build_queue.cpp
        renderer/transport/ray_layout.cpp
        renderer/transport/ray_scene.cpp
        renderer/visibility/frustum_culling.cpp
        renderer/visibility/indirect_draws.cpp
        renderer/visibility/visibility_geometry.cpp
        renderer/visibility/depth_pyramid.cpp
        input/actions.cpp
        runtime/level_simulation.cpp
        runtime/light_replication.cpp
        runtime/play_session.cpp
        runtime/play_replay.cpp
        runtime/play_state.cpp
        runtime/navigation_agent.cpp
        runtime/player_controls.cpp
        scene/authoring.cpp
        scene/component_edit.cpp
        scene/components.cpp
        scene/scene_instances.cpp
        scene/world_cells.cpp
        scene/terrain_proxy.cpp
        scene/terrain_regions.cpp
        scene/document.cpp
        scene/document_validation.cpp
        scene/particles.cpp
        scene/cloth.cpp
        scene/render_world.cpp
        scene/geometry_fixture.cpp
        scene/world_changes.cpp
        scene/glb_snapshot.cpp
        scene/animation.cpp
        scene/material_variants.cpp
        scene/navigation.cpp
        scene/navigation_mesh.cpp
        scene/procedural_authoring.cpp
        assets/catalog.cpp
        project/project_identity.cpp
        project/native_project.cpp
        project/content_files.cpp
        project/project_authoring.cpp
        project/project_authoring_session.cpp
        scene/render_settings.cpp
        scene/render_settings_codec.cpp
        scene/diagnostics_settings.cpp
        ui/typography.cpp
        ui/tajs_ui.cpp
        ui/software_compositor.cpp
        ui/gallery.cpp
        ui/gallery_examples.cpp
        ui/controls/containers.cpp
        ui/controls/inspection.cpp
        ui/controls/review.cpp
        ui/controls/collection.cpp
        ui/controls/controls.cpp
        ui/controls/interactions.cpp
        ui/controls/popup_menu.cpp
        ui/d3d12_compositor.cpp
        ui/glyph_atlas.cpp
        ui/text_layout.cpp
        ui/text_edit.cpp
)
add_library(Tajs::Engine ALIAS tajs_engine)
if(BUILD_TESTING)
    # The detached record layout must be identical across all consumers of the engine.
    target_compile_definitions(tajs_engine PUBLIC TAJS_SCENE_TEST_COMPONENT)
    set_property(SOURCE graphics/commands/command_queue.cpp APPEND PROPERTY COMPILE_DEFINITIONS TAJS_WITH_NATIVE_TESTS)
    set_property(SOURCE graphics/resources/resource.cpp APPEND PROPERTY COMPILE_DEFINITIONS TAJS_WITH_NATIVE_TESTS)
endif()

target_compile_features(tajs_engine PUBLIC cxx_std_23)
target_link_libraries(tajs_engine PUBLIC Tajs::ECS Tajs::GraphicsSDK)
target_link_libraries(tajs_engine PRIVATE tajs_storage_codecs tajs_foundations Jolt tajs_ufbx tajs_meshoptimizer tajs_draco_decoder tajs_basis_decoder tajs_webp_decoder tajs_exr_decoder)
target_include_directories(tajs_engine PUBLIC "${PROJECT_SOURCE_DIR}")
target_include_directories(tajs_engine SYSTEM PRIVATE "${PROJECT_SOURCE_DIR}/thirdparty")
# First-party strings and decoded asset paths use UTF-8 on every host.
target_compile_options(tajs_engine PUBLIC "$<$<CXX_COMPILER_ID:MSVC>:/utf-8>")
target_compile_definitions(tajs_engine PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_definitions(tajs_engine PRIVATE "$<$<CONFIG:Debug>:TAJS_D3D12_DEBUG_LAYER_DEFAULT>")
target_link_libraries(tajs_engine PRIVATE bcrypt d2d1 d3d12 dxgi dwrite comdlg32 dwmapi imm32 ole32 oleaut32 pdh shell32 uiautomationcore windowscodecs)
target_link_libraries(tajs_engine PRIVATE psapi dbghelp xaudio2)
tajs_configure_diagnostics(tajs_engine)
tajs_configure_profiler_adapters(tajs_engine)
if (MSVC)
    target_compile_options(tajs_engine PRIVATE /W4 /permissive-)
endif ()

set(boundary_check "${PROJECT_SOURCE_DIR}/cmake/CheckEngineBoundary.cmake")
include("${boundary_check}")
tajs_engine_sources(engine_sources "${CMAKE_CURRENT_SOURCE_DIR}" CONFIGURE_DEPENDS)
set(boundary_stamp "${CMAKE_CURRENT_BINARY_DIR}/engine-boundary.stamp")
add_custom_command(OUTPUT "${boundary_stamp}"
        COMMAND "${CMAKE_COMMAND}" "-DENGINE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}" -P "${boundary_check}"
        COMMAND "${CMAKE_COMMAND}" -E touch "${boundary_stamp}"
        DEPENDS "${boundary_check}" ${engine_sources}
        VERBATIM
)
add_custom_target(tajs_engine_boundary DEPENDS "${boundary_stamp}")
add_dependencies(tajs_engine tajs_engine_boundary)

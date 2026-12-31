include(FetchContent)
# Use a pinned release archive verified by its content hash.
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
FetchContent_Declare(googletest
    URL https://codeload.github.com/google/googletest/tar.gz/refs/tags/v1.17.0
    URL_HASH SHA256=65fab701d9829d38cb77c14acdc431d2108bfdbf8979e40eb8ae567edf10b27c
    EXCLUDE_FROM_ALL
)
FetchContent_MakeAvailable(googletest)

option(TAJS_INTERACTIVE_EDITOR_TESTS "Run developer workflows requiring a local desktop" OFF)
set(TAJS_RENDER_TEST_PROJECT "${CMAKE_CURRENT_BINARY_DIR}/rendering")
set(render_source "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/rendering")
file(GLOB_RECURSE render_inputs CONFIGURE_DEPENDS "${render_source}/*")
add_custom_command(OUTPUT "${TAJS_RENDER_TEST_PROJECT}/ready"
    COMMAND "${CMAKE_COMMAND}" "-DENGINE=$<TARGET_FILE:TajsEngine>" "-DSOURCE=${render_source}"
        "-DTARGET_DIR=${TAJS_RENDER_TEST_PROJECT}" -P "${CMAKE_CURRENT_SOURCE_DIR}/render_fixture.cmake"
    DEPENDS TajsEngine ${render_inputs} "${CMAKE_CURRENT_SOURCE_DIR}/render_fixture.cmake"
    VERBATIM)
add_custom_target(tajs_render_fixture ALL DEPENDS "${TAJS_RENDER_TEST_PROJECT}/ready")
add_library(tajs_native_tests OBJECT
    support/environment.cpp
    support/posed_chart.cpp
    native/assets/asset_codecs.cpp
    native/assets/dds_image.cpp
    native/assets/fbx_import.cpp
    native/assets/fbx_project.cpp
    native/assets/gltf_import.cpp
    native/assets/image_based_environment_math.cpp
    native/assets/material_parameters.cpp
    native/assets/material_graph.cpp
    native/assets/mesh_detail.cpp
    native/assets/native_asset_database.cpp
    native/assets/canonical_gltf.cpp
    native/assets/canonical_mesh.cpp
    native/assets/offline_geometry.cpp
    native/assets/canonical_mesh_codec.cpp
    native/assets/native_store.cpp
    native/assets/obj_import.cpp
    native/assets/obj_project.cpp
    native/assets/pbrt_import.cpp
    native/assets/ply_import.cpp
    native/assets/procedural_atmosphere.cpp
    native/assets/sky_reference.cpp
    native/assets/procedural_authoring.cpp
    native/assets/procedural_geometry.cpp
    native/assets/asset_publication.cpp
    native/assets/project_assets.cpp
    native/assets/terrain_geometry.cpp
    native/assets/l0_texture.cpp
    native/assets/l1_texture.cpp
    native/assets/texture_product.cpp
    native/assets/tga_image.cpp
    native/core/exr_image.cpp
    native/core/frame_worker.cpp
    native/core/log_history.cpp
    native/diagnostics/diagnostics_core.cpp
    native/diagnostics/diagnostics_platform.cpp
    native/diagnostics/graphics_submission_diagnostics.cpp
    native/diagnostics/graphics_timestamp_diagnostics.cpp
    native/ecs/ecs_core.cpp
    native/ecs/ecs_integration.cpp
    native/ecs/ecs_world.cpp
    native/editor/content_browser.cpp
    native/editor/document_views.cpp
    native/editor/editor_action_queue.cpp
    native/editor/imported_panel.cpp
    native/editor/navigation_job.cpp
    native/editor/settings.cpp
    native/editor/viewport_picking.cpp
    native/graphics/descriptor_publication.cpp
    native/graphics/graphics_runtime_diagnostics.cpp
    native/graphics/publication_diagnostics.cpp
    native/graphics/recording_lifetime.cpp
    native/graphics/resource_lifetimes.cpp
    native/input/actions.cpp
    native/renderer/atmosphere_view.cpp
    native/renderer/bump_mapping.cpp
    native/renderer/camera_projection.cpp
    native/renderer/canonical_gltf_hits.cpp
    native/renderer/caustic_comparison.cpp
    native/renderer/capture_report.cpp
    native/renderer/culling_decisions.cpp
    native/renderer/deferred_pipelines.cpp
    native/renderer/deformation_motion.cpp
    native/renderer/direct_light_comparison.cpp
    native/renderer/l0_coordinates.cpp
    native/renderer/l0_radiometry.cpp
    native/renderer/l2_visibility.cpp
    native/renderer/pixel_reference.cpp
    native/renderer/lighting_frame.cpp
    native/renderer/benchmark.cpp
    support/benchmark_metrics.cpp
    native/renderer/receiver_lights.cpp
    native/renderer/secondary_lighting.cpp
    native/renderer/material_coverage.cpp
    native/renderer/material_trial.cpp
    native/renderer/directional_cascades.cpp
    native/renderer/frame_plan.cpp
    native/renderer/fsr_upscaling.cpp
    native/renderer/geometry_comparison.cpp
    native/renderer/geometry_hierarchy.cpp
    native/renderer/geometry_scale.cpp
    native/renderer/shared_geometry.cpp
    native/renderer/particle_instances.cpp
    native/renderer/gpu_bvh.cpp
    native/renderer/indirect_route.cpp
    native/renderer/hdr_assets.cpp
    native/renderer/image_based_environment.cpp
    native/renderer/light_tree.cpp
    native/renderer/light_visibility.cpp
    native/renderer/local_lighting.cpp
    native/renderer/material_extensions.cpp
    native/renderer/mesh_lights.cpp
    native/renderer/metric_rendering.cpp
    native/renderer/motion_surface.cpp
    native/renderer/outdoor_sky.cpp
    native/renderer/path_reconstruction.cpp
    native/renderer/pbrt_transport.cpp
    native/renderer/l3_opaque.cpp
    native/renderer/mapped_geometry.cpp
    native/renderer/l3_sampling.cpp
    native/renderer/l3_glass.cpp
    native/renderer/l3_energy.cpp
    native/renderer/l3_axes.cpp
    native/renderer/l3_fiber.cpp
    native/renderer/l3_film.cpp
    native/renderer/l3_layers.cpp
    native/renderer/l3_limits.cpp
    native/renderer/l3_rough.cpp
    native/renderer/l4_aperture.cpp
    native/renderer/l4_direct.cpp
    native/renderer/l4_environment.cpp
    native/renderer/l4_cost.cpp
    native/renderer/l4_layers.cpp
    native/renderer/l4_sky.cpp
    native/renderer/l4_incident.cpp
    native/renderer/l4_visibility.cpp
    native/renderer/primary_modes.cpp
    native/renderer/primitive_topology.cpp
    native/renderer/probe_lighting.cpp
    native/renderer/probe_updates.cpp
    native/renderer/photon_caustics.cpp
    native/renderer/ray_traversal.cpp
    native/renderer/ray_update_comparison.cpp
    native/renderer/ray_layout_comparison.cpp
    native/renderer/reconstruction.cpp
    native/renderer/reference_path.cpp
    native/renderer/scattering_transport.cpp
    native/renderer/screen_diffuse.cpp
    native/renderer/shadow_segment.cpp
    native/renderer/terrain_rendering.cpp
    native/renderer/texture_sampling.cpp
    native/renderer/textured_scene.cpp
    native/renderer/view_layers.cpp
    native/renderer/visibility_pipeline.cpp
    native/renderer/mesh_lod.cpp
    native/renderer/mesh_displacement.cpp
    native/renderer/volume_sampling.cpp
    native/runtime/level_simulation.cpp
    native/runtime/play_session.cpp
    native/runtime/play_replay.cpp
    native/runtime/light_replication.cpp
    native/runtime/play_hud.cpp
    native/audio/spatial_audio.cpp
    native/runtime/player_controls.cpp
    native/scene/animation.cpp
    native/scene/camera_environment.cpp
    native/scene/geometry_fixture.cpp
    native/scene/composition_instances.cpp
    native/scene/entity_duplication.cpp
    native/scene/glb_snapshot.cpp
    native/scene/material_variants.cpp
    native/scene/navigation.cpp
    native/physics/decomposition.cpp
    native/physics/physics_world.cpp
    native/scene/native_scene.cpp
    native/scene/primitive_authoring.cpp
    native/scene/project_authoring_session.cpp
    native/scene/ray_acceleration.cpp
    native/scene/scene_hierarchy.cpp
    native/scene/scene_publication.cpp
    native/scene/scene_units.cpp
    native/scene/celestial_lighting.cpp
    native/scene/terrain_lod.cpp
    native/scene/outdoor.cpp
    native/scene/world_changes.cpp
    native/scene/world_layers.cpp
    native/scene/world_precision.cpp
    native/scene/particles.cpp
    native/scene/cloth.cpp
    native/scene/cloth_solver_gpu.cpp
    native/ui/tajs_ui.cpp
    native/ui/ui_composition.cpp
)
if(TAJS_INTERACTIVE_EDITOR_TESTS)
    target_sources(tajs_native_tests PRIVATE
        native/editor/workspace_input.cpp
        native/editor/device_recovery.cpp
        native/editor/viewport_residency.cpp
        native/editor/viewport_timeline.cpp
        native/editor/viewport_profile.cpp
        native/graphics/frame_generation.cpp
        native/ui/windows_automation.cpp
    )
endif()
set_source_files_properties(native/renderer/benchmark.cpp PROPERTIES COMPILE_DEFINITIONS
    "TAJS_BENCH_CONFIG=\"$<CONFIG>\";TAJS_BENCH_COMPILER=\"${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}\"")
set_property(SOURCE native/graphics/recording_lifetime.cpp APPEND PROPERTY COMPILE_DEFINITIONS TAJS_WITH_NATIVE_TESTS)
set_property(SOURCE native/editor/device_recovery.cpp APPEND PROPERTY COMPILE_DEFINITIONS TAJS_WITH_NATIVE_TESTS)
tajs_configure_build_identity(tajs_native_tests)
target_link_libraries(tajs_native_tests PRIVATE Tajs::Capture GTest::gtest tajs_exr_decoder)
target_include_directories(tajs_native_tests SYSTEM PRIVATE "${PROJECT_SOURCE_DIR}/thirdparty")
target_compile_definitions(tajs_native_tests PRIVATE TAJS_LAB_DIR="${TAJS_RENDER_TEST_PROJECT}"
    TAJS_TEST_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
if(MSVC)
    target_compile_options(tajs_native_tests PRIVATE /W4 /permissive-)
endif()
# Fixtures select the fields under test and rely on aggregate defaults for the rest.
# Keep diagnostics for incomplete positional initializers enabled.
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 22)
    target_compile_options(tajs_native_tests PRIVATE -Wno-missing-designated-field-initializers)
endif()
target_compile_definitions(TajsEngine PRIVATE TAJS_WITH_NATIVE_TESTS)
target_sources(TajsEngine PRIVATE "${PROJECT_SOURCE_DIR}/application/native_tests.cpp")
target_link_libraries(TajsEngine PRIVATE tajs_native_tests GTest::gtest)

include(GoogleTest)
gtest_discover_tests(TajsEngine
    DISCOVERY_MODE PRE_TEST
    # Opt-in workloads require separate artifacts or a local Lab Scene.
    TEST_FILTER "-AssetsTextureProducts.DISABLED_MetallicRoughnessBenchmark:RendererGeometryComparisonGpu.DISABLED_LabDemandRoute:RendererGeometryHierarchyCpu.DISABLED_LabHierarchy:RendererGeometryScaleGpu.DISABLED_Lab*"
    DISCOVERY_EXTRA_ARGS --test --test-in-process
    EXTRA_ARGS --test --test-in-process --gtest_repeat=1 --gtest_output=
    TEST_LIST tajs_discovered_tests
    DISCOVERY_TIMEOUT 30
)
set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES "${CMAKE_CURRENT_SOURCE_DIR}/native_metadata.cmake")

add_subdirectory(workflows)
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    add_test(NAME assets.storage_recovery COMMAND Python3::Interpreter
        "${CMAKE_CURRENT_SOURCE_DIR}/workflows/storage_recovery.py" "$<TARGET_FILE:TajsEngine>" "${CMAKE_CURRENT_BINARY_DIR}/recovery")
    set_tests_properties(assets.storage_recovery PROPERTIES LABELS "workflow;assets;cpu;small;regression" TIMEOUT 120)
    foreach(tool IN ITEMS diagnostics_tools diagnostics_capture_analysis diagnostics_overhead_study motion_benchmark render_metrics render_benchmark)
        add_test(NAME python.${tool} COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/python/${tool}.py")
        set_tests_properties(python.${tool} PROPERTIES LABELS "python;diagnostics;cpu;small;regression" TIMEOUT 120)
    endforeach()
    add_test(NAME python.development COMMAND "${Python3_EXECUTABLE}" -m unittest discover
        -s "${PROJECT_SOURCE_DIR}/tools/development" -t "${PROJECT_SOURCE_DIR}/tools" -p "test_*.py")
    set_tests_properties(python.development PROPERTIES LABELS "python;tooling;cpu;small;regression" TIMEOUT 120)
endif()

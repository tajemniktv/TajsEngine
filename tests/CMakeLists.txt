# Keep Debug test symbols without creating an incremental linker database per executable.
if(MSVC)
    add_link_options("$<$<CONFIG:Debug>:/INCREMENTAL:NO>")
endif()

set(tajs_lab_directory "${PROJECT_SOURCE_DIR}/projects/Lab" CACHE PATH "Lab fixture project used by integration tests")
add_executable(tajs_diagnostics_core_test diagnostics_core.cpp)
target_link_libraries(tajs_diagnostics_core_test PRIVATE Tajs::Engine)
target_include_directories(tajs_diagnostics_core_test SYSTEM PRIVATE "${PROJECT_SOURCE_DIR}/thirdparty")
add_test(NAME diagnostics.core COMMAND tajs_diagnostics_core_test "${CMAKE_CURRENT_BINARY_DIR}/diagnostics-core")
add_executable(tajs_graphics_submission_diagnostics_test graphics_submission_diagnostics.cpp)
target_include_directories(tajs_graphics_submission_diagnostics_test PRIVATE "${PROJECT_SOURCE_DIR}")
target_compile_features(tajs_graphics_submission_diagnostics_test PRIVATE cxx_std_23)
add_test(NAME diagnostics.submission COMMAND tajs_graphics_submission_diagnostics_test)
add_executable(tajs_graphics_timestamp_diagnostics_test graphics_timestamp_diagnostics.cpp)
target_include_directories(tajs_graphics_timestamp_diagnostics_test PRIVATE "${PROJECT_SOURCE_DIR}")
target_compile_features(tajs_graphics_timestamp_diagnostics_test PRIVATE cxx_std_23)
add_test(NAME diagnostics.timestamps COMMAND tajs_graphics_timestamp_diagnostics_test)
add_executable(tajs_diagnostics_platform_test diagnostics_platform.cpp)
target_link_libraries(tajs_diagnostics_platform_test PRIVATE Tajs::Engine)
add_test(NAME diagnostics.platform COMMAND tajs_diagnostics_platform_test "${CMAKE_CURRENT_BINARY_DIR}/diagnostics-platform")
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    add_test(NAME diagnostics.external_tools COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/diagnostics_tools.py")
    add_test(NAME diagnostics.capture_analysis COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/diagnostics_capture_analysis.py")
    add_test(NAME diagnostics.overhead_study COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/diagnostics_overhead_study.py")
endif()
add_compile_definitions(TAJS_LAB_DIR="${tajs_lab_directory}")

add_executable(tajs_ecs_core_test ecs_core.cpp)
target_link_libraries(tajs_ecs_core_test PRIVATE Tajs::ECS)
add_test(NAME ecs.core COMMAND tajs_ecs_core_test)
add_executable(tajs_ecs_world_test ecs_world.cpp)
target_link_libraries(tajs_ecs_world_test PRIVATE Tajs::Engine)
add_test(NAME ecs.world COMMAND tajs_ecs_world_test)
add_executable(tajs_ecs_integration_test ecs_integration.cpp)
target_link_libraries(tajs_ecs_integration_test PRIVATE Tajs::Engine)
add_test(NAME ecs.publication COMMAND tajs_ecs_integration_test)
add_executable(tajs_ecs_benchmark ecs_benchmark.cpp)
target_link_libraries(tajs_ecs_benchmark PRIVATE Tajs::ECS)
if(MSVC)
    target_compile_options(tajs_ecs_core_test PRIVATE /W4 /permissive-)
    target_compile_options(tajs_ecs_world_test PRIVATE /W4 /permissive-)
    target_compile_options(tajs_ecs_integration_test PRIVATE /W4 /permissive-)
    target_compile_options(tajs_ecs_benchmark PRIVATE /W4 /permissive-)
endif()

add_test(NAME renderer.warp_capture
    COMMAND TajsEngine --open "${tajs_lab_directory}/Lab.tproject" --all-levels --warp --size 320x180
            --capture-dir "${CMAKE_CURRENT_BINARY_DIR}/captures"
)

add_test(NAME scene.property_authoring
    COMMAND "${CMAKE_COMMAND}" "-DENGINE=$<TARGET_FILE:TajsEngine>"
            "-DROOT=${CMAKE_CURRENT_BINARY_DIR}/property-authoring"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/property_authoring.cmake"
)

add_executable(tajs_capture_report_test capture_report.cpp)
target_link_libraries(tajs_capture_report_test PRIVATE Tajs::Capture)
add_dependencies(tajs_capture_report_test TajsEngineAssets)
if(MSVC)
    target_compile_options(tajs_capture_report_test PRIVATE /W4 /permissive-)
endif()
add_test(NAME renderer.capture_report_fallback
    COMMAND "${CMAKE_COMMAND}"
            "-Dcapturer=$<TARGET_FILE:tajs_capture_report_test>"
            "-Dassets=$<TARGET_FILE_DIR:TajsEngine>/assets"
            "-Doutput=${CMAKE_CURRENT_BINARY_DIR}/capture-report"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/capture_report.cmake"
)

add_executable(tajs_log_history_test log_history.cpp)
target_link_libraries(tajs_log_history_test PRIVATE Tajs::Engine)
if(MSVC)
    target_compile_options(tajs_log_history_test PRIVATE /W4 /permissive-)
endif()
add_test(NAME core.log_history COMMAND tajs_log_history_test "${CMAKE_CURRENT_BINARY_DIR}/log-history")

add_executable(tajs_scene_publication_test scene_publication.cpp)
target_link_libraries(tajs_scene_publication_test PRIVATE Tajs::Engine)
if(MSVC)
    target_compile_options(tajs_scene_publication_test PRIVATE /W4 /permissive-)
endif()
add_dependencies(tajs_scene_publication_test TajsEngineAssets)
add_test(NAME scene.publication
    COMMAND tajs_scene_publication_test "$<TARGET_FILE_DIR:TajsEngine>/assets"
)


add_executable(tajs_gltf_import_test gltf_import.cpp)
target_link_libraries(tajs_gltf_import_test PRIVATE Tajs::Engine)
if(MSVC)
    target_compile_options(tajs_gltf_import_test PRIVATE /W4 /permissive-)
endif()
add_test(NAME assets.gltf_import COMMAND tajs_gltf_import_test "${CMAKE_CURRENT_BINARY_DIR}/gltf-import")

add_executable(tajs_asset_codecs_test asset_codecs.cpp)
target_link_libraries(tajs_asset_codecs_test PRIVATE Tajs::Engine)
add_test(NAME assets.codecs COMMAND tajs_asset_codecs_test)

add_executable(tajs_material_parameters_test material_parameters.cpp)
target_link_libraries(tajs_material_parameters_test PRIVATE Tajs::Engine)
add_test(NAME assets.material_parameters COMMAND tajs_material_parameters_test)

add_executable(tajs_material_extensions_test material_extensions.cpp)
target_link_libraries(tajs_material_extensions_test PRIVATE Tajs::Capture)
add_dependencies(tajs_material_extensions_test TajsEngineAssets)
add_test(NAME renderer.material_extensions COMMAND tajs_material_extensions_test "$<TARGET_FILE_DIR:TajsEngine>/assets")

add_executable(tajs_bump_mapping_test bump_mapping.cpp)
target_link_libraries(tajs_bump_mapping_test PRIVATE Tajs::Capture)
add_dependencies(tajs_bump_mapping_test TajsEngineAssets)
add_test(NAME renderer.bump_mapping COMMAND tajs_bump_mapping_test "$<TARGET_FILE_DIR:TajsEngine>/assets")

add_executable(tajs_texture_sampling_test texture_sampling.cpp)
target_link_libraries(tajs_texture_sampling_test PRIVATE Tajs::Engine)
add_dependencies(tajs_texture_sampling_test TajsEngineAssets)
add_test(NAME renderer.texture_sampling COMMAND tajs_texture_sampling_test "$<TARGET_FILE_DIR:TajsEngine>/assets")

add_executable(tajs_volume_sampling_test volume_sampling.cpp)
target_link_libraries(tajs_volume_sampling_test PRIVATE Tajs::Engine)
add_dependencies(tajs_volume_sampling_test TajsEngineAssets)
add_test(NAME renderer.volume_sampling COMMAND tajs_volume_sampling_test "$<TARGET_FILE_DIR:TajsEngine>/assets")
add_executable(tajs_pbrt_transport_test pbrt_transport.cpp)
target_link_libraries(tajs_pbrt_transport_test PRIVATE Tajs::Capture)
add_dependencies(tajs_pbrt_transport_test TajsEngineAssets)
add_test(NAME renderer.pbrt_transport COMMAND tajs_pbrt_transport_test "$<TARGET_FILE_DIR:TajsEngine>/assets")

add_executable(tajs_scattering_transport_test scattering_transport.cpp)
target_link_libraries(tajs_scattering_transport_test PRIVATE Tajs::Capture)
add_dependencies(tajs_scattering_transport_test TajsEngineAssets)
add_test(NAME renderer.scattering_transport COMMAND tajs_scattering_transport_test "$<TARGET_FILE_DIR:TajsEngine>/assets")

add_executable(tajs_animation_test animation.cpp)
target_link_libraries(tajs_animation_test PRIVATE Tajs::Engine)
add_test(NAME scene.animation COMMAND tajs_animation_test "${CMAKE_CURRENT_BINARY_DIR}/animation")
add_executable(tajs_material_variants_test material_variants.cpp)
target_link_libraries(tajs_material_variants_test PRIVATE Tajs::Engine)
add_test(NAME scene.material_variants COMMAND tajs_material_variants_test "${CMAKE_CURRENT_BINARY_DIR}/material-variants")
add_executable(tajs_image_based_environment_math_test image_based_environment_math.cpp)
target_link_libraries(tajs_image_based_environment_math_test PRIVATE Tajs::Engine)
add_test(NAME assets.image_based_environment_math COMMAND tajs_image_based_environment_math_test)
add_executable(tajs_image_based_environment_test image_based_environment.cpp)
target_link_libraries(tajs_image_based_environment_test PRIVATE Tajs::Engine)
add_dependencies(tajs_image_based_environment_test TajsEngineAssets)
add_test(NAME renderer.image_based_environment COMMAND tajs_image_based_environment_test "$<TARGET_FILE_DIR:TajsEngine>/assets" "${CMAKE_CURRENT_BINARY_DIR}/image-based-environment")
add_executable(tajs_gltf_runtime_probe "${PROJECT_SOURCE_DIR}/tools/validation/gltf_runtime_probe.cpp")
target_link_libraries(tajs_gltf_runtime_probe PRIVATE Tajs::Engine)

add_executable(tajs_gltf_render_probe "${PROJECT_SOURCE_DIR}/tools/validation/gltf_render_probe.cpp")
target_link_libraries(tajs_gltf_render_probe PRIVATE Tajs::Capture)
add_dependencies(tajs_gltf_render_probe TajsEngineAssets)

add_executable(tajs_ply_import_test ply_import.cpp)
target_link_libraries(tajs_ply_import_test PRIVATE Tajs::Engine)
add_test(NAME assets.ply_import COMMAND tajs_ply_import_test)

add_executable(tajs_pbrt_import_test pbrt_import.cpp)
target_link_libraries(tajs_pbrt_import_test PRIVATE Tajs::Engine)
if(MSVC)
    target_compile_options(tajs_pbrt_import_test PRIVATE /W4 /permissive-)
endif()
add_test(NAME assets.pbrt_import COMMAND tajs_pbrt_import_test "${CMAKE_CURRENT_BINARY_DIR}/pbrt-import")

add_executable(tajs_textured_scene_test textured_scene.cpp)
target_link_libraries(tajs_textured_scene_test PRIVATE Tajs::Capture)
if(MSVC)
    target_compile_options(tajs_textured_scene_test PRIVATE /W4 /permissive-)
endif()
add_dependencies(tajs_textured_scene_test TajsEngineAssets)
add_test(NAME renderer.textured_scene
    COMMAND tajs_textured_scene_test "$<TARGET_FILE_DIR:TajsEngine>/assets"
)


add_executable(tajs_ray_acceleration_test ray_acceleration.cpp)
target_link_libraries(tajs_ray_acceleration_test PRIVATE Tajs::Engine)
if(MSVC)
    target_compile_options(tajs_ray_acceleration_test PRIVATE /W4 /permissive-)
endif()
add_test(NAME scene.ray_acceleration COMMAND tajs_ray_acceleration_test)

add_executable(tajs_local_lighting_test local_lighting.cpp)
target_link_libraries(tajs_local_lighting_test PRIVATE Tajs::Engine)
if(MSVC)
    target_compile_options(tajs_local_lighting_test PRIVATE /W4 /permissive-)
endif()
add_dependencies(tajs_local_lighting_test TajsEngineAssets)
add_test(NAME renderer.local_lighting
    COMMAND tajs_local_lighting_test "$<TARGET_FILE_DIR:TajsEngine>/assets"
)


add_executable(tajs_reference_path_test reference_path.cpp)
target_link_libraries(tajs_reference_path_test PRIVATE Tajs::Engine)
if(MSVC)
    target_compile_options(tajs_reference_path_test PRIVATE /W4 /permissive-)
endif()
add_dependencies(tajs_reference_path_test TajsEngineAssets)
add_test(NAME renderer.reference_path
    COMMAND tajs_reference_path_test "$<TARGET_FILE_DIR:TajsEngine>/assets"
)

add_executable(tajs_reconstruction_test reconstruction.cpp)
target_link_libraries(tajs_reconstruction_test PRIVATE Tajs::Engine)
if(MSVC)
    target_compile_options(tajs_reconstruction_test PRIVATE /W4 /permissive-)
endif()
add_dependencies(tajs_reconstruction_test TajsEngineAssets)
add_test(NAME renderer.reconstruction
    COMMAND tajs_reconstruction_test "$<TARGET_FILE_DIR:TajsEngine>/assets"
)

add_executable(tajs_metric_rendering_test metric_rendering.cpp)
target_link_libraries(tajs_metric_rendering_test PRIVATE Tajs::Engine)
if(MSVC)
    target_compile_options(tajs_metric_rendering_test PRIVATE /W4 /permissive-)
endif()
add_dependencies(tajs_metric_rendering_test TajsEngineAssets)
add_test(NAME renderer.metric_rendering
    COMMAND tajs_metric_rendering_test "$<TARGET_FILE_DIR:TajsEngine>/assets"
)

add_executable(tajs_scene_units_test scene_units.cpp)
target_link_libraries(tajs_scene_units_test PRIVATE Tajs::Capture)
if(MSVC)
    target_compile_options(tajs_scene_units_test PRIVATE /W4 /permissive-)
endif()
add_test(NAME scene.units
    COMMAND tajs_scene_units_test "${CMAKE_CURRENT_BINARY_DIR}/scene-units"
)


add_executable(tajs_frame_plan_test frame_plan.cpp)
target_link_libraries(tajs_frame_plan_test PRIVATE Tajs::Engine)
add_test(NAME renderer.frame_plan COMMAND tajs_frame_plan_test)

add_executable(tajs_visibility_pipeline_test visibility_pipeline.cpp)
target_link_libraries(tajs_visibility_pipeline_test PRIVATE Tajs::Capture)
add_dependencies(tajs_visibility_pipeline_test TajsEngineAssets)
add_test(NAME renderer.visibility_pipeline
    COMMAND tajs_visibility_pipeline_test "$<TARGET_FILE_DIR:TajsEngine>/assets"
)
if(MSVC)
    target_compile_options(tajs_visibility_pipeline_test PRIVATE /W4 /permissive-)
endif()

add_executable(tajs_motion_surface_test motion_surface.cpp)
target_link_libraries(tajs_motion_surface_test PRIVATE Tajs::Capture)
add_dependencies(tajs_motion_surface_test TajsEngineAssets)
add_test(NAME renderer.motion_surface
    COMMAND tajs_motion_surface_test "$<TARGET_FILE_DIR:TajsEngine>/assets"
)
if(MSVC)
    target_compile_options(tajs_frame_plan_test PRIVATE /W4 /permissive-)
    target_compile_options(tajs_motion_surface_test PRIVATE /W4 /permissive-)
endif()

add_executable(tajs_scene_hierarchy_test scene_hierarchy.cpp)
target_link_libraries(tajs_scene_hierarchy_test PRIVATE Tajs::Engine)
if(MSVC)
    target_compile_options(tajs_scene_hierarchy_test PRIVATE /W4 /permissive-)
endif()
add_test(NAME scene.hierarchy
    COMMAND tajs_scene_hierarchy_test "${CMAKE_CURRENT_BINARY_DIR}/scene-hierarchy"
)

add_executable(tajs_entity_duplication_test entity_duplication.cpp)
target_link_libraries(tajs_entity_duplication_test PRIVATE Tajs::Engine)
if(MSVC)
    target_compile_options(tajs_entity_duplication_test PRIVATE /W4 /permissive-)
endif()
add_test(NAME scene.entity_duplication COMMAND tajs_entity_duplication_test)

# Managed source snapshots can exceed MAX_PATH under the CTest build directory.
add_executable(tajs_project_assets_test project_assets.cpp "../editor/tajsengine.manifest")
target_link_libraries(tajs_project_assets_test PRIVATE Tajs::Engine)
if(MSVC)
    target_compile_options(tajs_project_assets_test PRIVATE /W4 /permissive-)
endif()
add_test(NAME assets.reimport_material_authoring
    COMMAND tajs_project_assets_test "${CMAKE_CURRENT_BINARY_DIR}/project-assets"
)

add_executable(tajs_resource_lifetimes_test resource_lifetimes.cpp)
target_link_libraries(tajs_resource_lifetimes_test PRIVATE Tajs::Capture)
add_dependencies(tajs_resource_lifetimes_test TajsEngineAssets)
if(MSVC)
    target_compile_options(tajs_resource_lifetimes_test PRIVATE /W4 /permissive-)
endif()
add_test(NAME graphics.resource_lifetimes
    COMMAND tajs_resource_lifetimes_test "$<TARGET_FILE_DIR:TajsEngine>/assets"
)

add_executable(tajs_ui_test tajs_ui.cpp)
target_link_libraries(tajs_ui_test PRIVATE Tajs::Engine)
if(MSVC)
    target_compile_options(tajs_ui_test PRIVATE /W4 /permissive-)
endif()
add_test(NAME ui.retained_core COMMAND tajs_ui_test)

add_executable(tajs_native_asset_database_test native_asset_database.cpp)
target_link_libraries(tajs_native_asset_database_test PRIVATE Tajs::Engine)
add_test(NAME assets.native_database COMMAND tajs_native_asset_database_test "${CMAKE_CURRENT_BINARY_DIR}/native-assets")
add_executable(tajs_native_scene_test native_scene.cpp)
target_link_libraries(tajs_native_scene_test PRIVATE Tajs::Engine)
add_test(NAME scene.native_components COMMAND tajs_native_scene_test)
add_executable(tajs_authoring_session_test project_authoring_session.cpp)
target_link_libraries(tajs_authoring_session_test PRIVATE Tajs::Engine)
add_test(NAME scene.project_authoring_session
    COMMAND tajs_authoring_session_test "${CMAKE_CURRENT_BINARY_DIR}/authoring-session"
)
add_executable(tajs_composition_instances_test composition_instances.cpp)
target_link_libraries(tajs_composition_instances_test PRIVATE Tajs::Engine)
if(MSVC)
    target_compile_options(tajs_composition_instances_test PRIVATE /W4 /permissive-)
endif()
add_test(NAME scene.composition_instances
    COMMAND tajs_composition_instances_test "${CMAKE_CURRENT_BINARY_DIR}/composition-instances"
)
add_test(NAME assets.native_storage
    COMMAND "${CMAKE_COMMAND}" "-DENGINE=$<TARGET_FILE:TajsEngine>"
            "-DROOT=${CMAKE_CURRENT_BINARY_DIR}/native-storage"
            "-DFIXTURE=${tajs_lab_directory}/Sources/Textured.gltf"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/native_storage.cmake"
)
add_executable(tajs_native_store_test native_store.cpp)
target_link_libraries(tajs_native_store_test PRIVATE Tajs::Engine)
add_test(NAME assets.native_transactions
    COMMAND tajs_native_store_test "${CMAKE_CURRENT_BINARY_DIR}/native-transactions"
)
add_executable(tajs_texture_product_test texture_product.cpp)
target_link_libraries(tajs_texture_product_test PRIVATE Tajs::Engine)
add_test(NAME assets.texture_products
    COMMAND tajs_texture_product_test "${CMAKE_CURRENT_BINARY_DIR}/texture-products"
)
add_executable(tajs_settings_test settings.cpp ../editor/render_preferences.cpp)
target_link_libraries(tajs_settings_test PRIVATE Tajs::Engine)
target_include_directories(tajs_settings_test SYSTEM PRIVATE "${PROJECT_SOURCE_DIR}/thirdparty")
add_test(NAME settings.typed_scopes COMMAND tajs_settings_test "${CMAKE_CURRENT_BINARY_DIR}/typed-settings")

add_executable(tajs_document_views_test document_views.cpp ../editor/diagnostics/retained_history.cpp)
target_link_libraries(tajs_document_views_test PRIVATE Tajs::Engine)
add_test(NAME editor.document_views COMMAND tajs_document_views_test)

add_executable(tajs_content_browser_test content_browser.cpp ../editor/content_browser.cpp ../editor/scene_tools.cpp)
target_link_libraries(tajs_content_browser_test PRIVATE Tajs::Engine)
add_test(NAME editor.content_browser
    COMMAND tajs_content_browser_test "${CMAKE_CURRENT_BINARY_DIR}/content-browser"
)

add_executable(tajs_viewport_picking_test viewport_picking.cpp ../editor/scene_tools.cpp ../editor/transform_gizmo.cpp)
target_link_libraries(tajs_viewport_picking_test PRIVATE Tajs::Engine)
add_test(NAME editor.viewport_picking COMMAND tajs_viewport_picking_test)

add_executable(tajs_editor_action_queue_test editor_action_queue.cpp)
target_link_libraries(tajs_editor_action_queue_test PRIVATE Tajs::Engine)
add_test(NAME editor.command_queue COMMAND tajs_editor_action_queue_test)

option(TAJS_INTERACTIVE_EDITOR_TESTS "Run Windows Editor workflow tests on the local desktop" OFF)
if(TAJS_INTERACTIVE_EDITOR_TESTS)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_test(NAME editor.material_pending_save
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/material_pending_save.py" "$<TARGET_FILE:TajsEngine>"
    )
    set_tests_properties(editor.material_pending_save PROPERTIES RUN_SERIAL TRUE TIMEOUT 300 LABELS "interactive")
    add_test(NAME editor.composition_authoring
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/composition_authoring.py" "$<TARGET_FILE:TajsEngine>"
    )
    set_tests_properties(editor.composition_authoring PROPERTIES RUN_SERIAL TRUE TIMEOUT 240 LABELS "interactive")
    add_test(NAME editor.hierarchy_creation
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/hierarchy_creation.py" "$<TARGET_FILE:TajsEngine>"
    )
    set_tests_properties(editor.hierarchy_creation PROPERTIES RUN_SERIAL TRUE TIMEOUT 240 LABELS "interactive")
    add_test(NAME editor.entity_authoring
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/entity_authoring.py" "$<TARGET_FILE:TajsEngine>"
    )
    set_tests_properties(editor.entity_authoring PROPERTIES RUN_SERIAL TRUE TIMEOUT 240 LABELS "interactive")
endif()

add_executable(tajs_primitive_authoring_test primitive_authoring.cpp)
target_link_libraries(tajs_primitive_authoring_test PRIVATE Tajs::Engine)
add_test(NAME scene.primitive_authoring COMMAND tajs_primitive_authoring_test "${CMAKE_CURRENT_BINARY_DIR}/primitive-authoring")

add_executable(tajs_procedural_geometry_test procedural_geometry.cpp)
target_link_libraries(tajs_procedural_geometry_test PRIVATE Tajs::Engine)
add_test(NAME assets.procedural_geometry COMMAND tajs_procedural_geometry_test)
add_executable(tajs_terrain_geometry_test terrain_geometry.cpp)
target_link_libraries(tajs_terrain_geometry_test PRIVATE Tajs::Engine)
add_test(NAME assets.terrain_geometry COMMAND tajs_terrain_geometry_test)
add_executable(tajs_terrain_lod_test terrain_lod.cpp)
target_link_libraries(tajs_terrain_lod_test PRIVATE Tajs::Engine)
add_test(NAME scene.terrain_lod COMMAND tajs_terrain_lod_test "${CMAKE_CURRENT_BINARY_DIR}/terrain-lod")
add_executable(tajs_terrain_rendering_test terrain_rendering.cpp)
target_link_libraries(tajs_terrain_rendering_test PRIVATE Tajs::Capture)
add_dependencies(tajs_terrain_rendering_test TajsEngineAssets)
add_test(NAME renderer.terrain COMMAND tajs_terrain_rendering_test "$<TARGET_FILE_DIR:TajsEngine>/assets")
add_executable(tajs_procedural_atmosphere_test procedural_atmosphere.cpp)
target_link_libraries(tajs_procedural_atmosphere_test PRIVATE Tajs::Engine)
add_test(NAME assets.procedural_atmosphere COMMAND tajs_procedural_atmosphere_test)
add_executable(tajs_procedural_authoring_test procedural_authoring.cpp)
target_link_libraries(tajs_procedural_authoring_test PRIVATE Tajs::Engine)
add_test(NAME assets.procedural_authoring COMMAND tajs_procedural_authoring_test "${CMAKE_CURRENT_BINARY_DIR}/procedural-authoring")
add_executable(tajs_deformation_motion_test deformation_motion.cpp)
target_link_libraries(tajs_deformation_motion_test PRIVATE Tajs::Engine)
add_dependencies(tajs_deformation_motion_test TajsEngineAssets)
add_test(NAME renderer.deformation_motion COMMAND tajs_deformation_motion_test "$<TARGET_FILE_DIR:TajsEngine>/assets")

add_executable(tajs_tga_image_test tga_image.cpp)
target_link_libraries(tajs_tga_image_test PRIVATE Tajs::Engine)
add_test(NAME assets.tga_image COMMAND tajs_tga_image_test)

add_executable(tajs_obj_import_test obj_import.cpp)
target_link_libraries(tajs_obj_import_test PRIVATE Tajs::Engine)
add_test(NAME assets.obj_import COMMAND tajs_obj_import_test "${CMAKE_CURRENT_BINARY_DIR}/obj-import" "${CMAKE_CURRENT_SOURCE_DIR}/assets/obj")
add_executable(tajs_obj_project_test obj_project.cpp "../editor/tajsengine.manifest")
target_link_libraries(tajs_obj_project_test PRIVATE Tajs::Engine)
add_test(NAME assets.obj_project COMMAND tajs_obj_project_test "${CMAKE_CURRENT_BINARY_DIR}/obj-project" "${CMAKE_CURRENT_SOURCE_DIR}/assets/obj")

add_executable(tajs_dds_image_test dds_image.cpp)
target_link_libraries(tajs_dds_image_test PRIVATE Tajs::Engine)
add_test(NAME assets.dds_image COMMAND tajs_dds_image_test)
add_executable(tajs_fbx_import_test fbx_import.cpp)
target_link_libraries(tajs_fbx_import_test PRIVATE Tajs::Engine)
add_test(NAME assets.fbx_import COMMAND tajs_fbx_import_test "${CMAKE_CURRENT_BINARY_DIR}/fbx-import" "${CMAKE_CURRENT_SOURCE_DIR}/assets/fbx")
add_executable(tajs_fbx_project_test fbx_project.cpp "../editor/tajsengine.manifest")
target_link_libraries(tajs_fbx_project_test PRIVATE Tajs::Engine)
add_test(NAME assets.fbx_project COMMAND tajs_fbx_project_test "${CMAKE_CURRENT_BINARY_DIR}/fbx-project" "${CMAKE_CURRENT_SOURCE_DIR}/assets/fbx")

add_executable(tajs_view_layers_test view_layers.cpp)
target_link_libraries(tajs_view_layers_test PRIVATE Tajs::Engine)
add_dependencies(tajs_view_layers_test TajsEngineAssets)
add_test(NAME renderer.view_layers COMMAND tajs_view_layers_test "$<TARGET_FILE_DIR:TajsEngine>/assets")

add_executable(tajs_path_reconstruction_test path_reconstruction.cpp)
target_link_libraries(tajs_path_reconstruction_test PRIVATE Tajs::Engine)
add_dependencies(tajs_path_reconstruction_test TajsEngineAssets)
add_test(NAME renderer.path_reconstruction COMMAND tajs_path_reconstruction_test "$<TARGET_FILE_DIR:TajsEngine>/assets")

add_executable(tajs_primary_modes_test primary_modes.cpp)
target_link_libraries(tajs_primary_modes_test PRIVATE Tajs::Engine)
add_dependencies(tajs_primary_modes_test TajsEngineAssets)
add_test(NAME renderer.primary_modes COMMAND tajs_primary_modes_test "$<TARGET_FILE_DIR:TajsEngine>/assets")

add_test(NAME graphics.shader_model_6_8 COMMAND TajsEngine --graphics-info --warp)
add_executable(tajs_directional_cascades_test directional_cascades.cpp)
target_link_libraries(tajs_directional_cascades_test PRIVATE Tajs::Engine)
add_test(NAME renderer.directional_cascades COMMAND tajs_directional_cascades_test)
add_executable(tajs_light_tree_test light_tree.cpp)
target_link_libraries(tajs_light_tree_test PRIVATE Tajs::Engine)
add_test(NAME renderer.light_tree COMMAND tajs_light_tree_test)
add_executable(tajs_light_visibility_test light_visibility.cpp)
target_link_libraries(tajs_light_visibility_test PRIVATE Tajs::Engine)
add_dependencies(tajs_light_visibility_test TajsEngineAssets)
add_test(NAME renderer.light_visibility COMMAND tajs_light_visibility_test "$<TARGET_FILE_DIR:TajsEngine>/assets")
add_executable(tajs_probe_updates_test probe_updates.cpp)
target_link_libraries(tajs_probe_updates_test PRIVATE Tajs::Engine)
add_test(NAME renderer.probe_updates COMMAND tajs_probe_updates_test)
add_executable(tajs_probe_lighting_test probe_lighting.cpp)
target_link_libraries(tajs_probe_lighting_test PRIVATE Tajs::Engine)
add_dependencies(tajs_probe_lighting_test TajsEngineAssets)
add_test(NAME renderer.probe_lighting COMMAND tajs_probe_lighting_test "$<TARGET_FILE_DIR:TajsEngine>/assets")
if(TAJS_INTERACTIVE_EDITOR_TESTS)
    add_test(NAME editor.primitive_authoring
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/primitive_authoring.py" "$<TARGET_FILE:TajsEngine>")
    set_tests_properties(editor.primitive_authoring PROPERTIES RUN_SERIAL TRUE TIMEOUT 300 LABELS "interactive")
    add_test(NAME editor.renderer_authoring
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/renderer_authoring.py" "$<TARGET_FILE:TajsEngine>")
    set_tests_properties(editor.renderer_authoring PROPERTIES RUN_SERIAL TRUE TIMEOUT 480 LABELS "interactive")
    add_test(NAME editor.model_import_workflow
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/model_import_workflow.py" "$<TARGET_FILE:TajsEngine>")
    set_tests_properties(editor.model_import_workflow PROPERTIES RUN_SERIAL TRUE TIMEOUT 480 LABELS "interactive")
endif()

tajs_graphics_runtime(tajs_tests_graphics_runtime tajs_capture_report_test)
if(TARGET tajs_pix_runtime)
    # Existing GPU tests also link the optional marker runtime. Keep its copy on
    # the shared directory target so a fresh targeted build is self-contained
    # and parallel test links do not race to write the same DLL.
    add_custom_command(TARGET tajs_tests_graphics_runtime POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:tajs_pix_runtime>" "$<TARGET_FILE_DIR:tajs_capture_report_test>"
        VERBATIM)
endif()
add_executable(tajs_graphics_runtime_diagnostics_test graphics_runtime_diagnostics.cpp)
target_link_libraries(tajs_graphics_runtime_diagnostics_test PRIVATE Tajs::Engine)
add_dependencies(tajs_graphics_runtime_diagnostics_test TajsEngineAssets tajs_tests_graphics_runtime)
add_test(NAME graphics.runtime_diagnostics COMMAND tajs_graphics_runtime_diagnostics_test "$<TARGET_FILE_DIR:TajsEngine>/assets")
set_tests_properties(graphics.runtime_diagnostics PROPERTIES TIMEOUT 180)
get_property(tajs_test_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(target IN LISTS tajs_test_targets)
    get_target_property(target_type ${target} TYPE)
    if(target_type STREQUAL "EXECUTABLE")
        add_dependencies(${target} tajs_tests_graphics_runtime)
    endif()
endforeach()

add_executable(tajs_ui_composition_test ui_composition.cpp)
target_link_libraries(tajs_ui_composition_test PRIVATE Tajs::Engine)
add_dependencies(tajs_ui_composition_test TajsEngineAssets tajs_tests_graphics_runtime)
add_test(NAME ui.composition COMMAND tajs_ui_composition_test "$<TARGET_FILE_DIR:TajsEngine>/assets")

add_executable(tajs_frame_generation_test frame_generation.cpp)
target_link_libraries(tajs_frame_generation_test PRIVATE Tajs::Engine)
tajs_fsr_runtime(TajsFrameGenerationRuntime tajs_frame_generation_test)
add_dependencies(tajs_frame_generation_test TajsFrameGenerationRuntime TajsEngineAssets tajs_tests_graphics_runtime)
if(TAJS_INTERACTIVE_EDITOR_TESTS)
    add_test(NAME graphics.frame_generation COMMAND tajs_frame_generation_test "$<TARGET_FILE_DIR:TajsEngine>/assets")
    set_tests_properties(graphics.frame_generation PROPERTIES SKIP_RETURN_CODE 77)
endif()

add_executable(tajs_fsr_upscaling_test fsr_upscaling.cpp)
target_link_libraries(tajs_fsr_upscaling_test PRIVATE Tajs::Engine)
add_dependencies(tajs_fsr_upscaling_test TajsEngineAssets TajsFrameGenerationRuntime tajs_tests_graphics_runtime)
add_test(NAME renderer.fsr_upscaling COMMAND tajs_fsr_upscaling_test "$<TARGET_FILE_DIR:TajsEngine>/assets")
set_tests_properties(renderer.fsr_upscaling PROPERTIES SKIP_RETURN_CODE 77)

add_executable(tajs_descriptor_publication_test descriptor_publication.cpp)
target_link_libraries(tajs_descriptor_publication_test PRIVATE Tajs::Engine)
add_dependencies(tajs_descriptor_publication_test TajsEngineAssets tajs_tests_graphics_runtime)
add_test(NAME graphics.descriptor_publication COMMAND tajs_descriptor_publication_test "$<TARGET_FILE_DIR:TajsEngine>/assets")
add_test(NAME graphics.descriptor_tier4 COMMAND tajs_descriptor_publication_test "$<TARGET_FILE_DIR:TajsEngine>/assets" --hardware --require-tier4)
set_tests_properties(graphics.descriptor_tier4 PROPERTIES SKIP_RETURN_CODE 77)

add_executable(tajs_camera_environment_test camera_environment.cpp)
target_link_libraries(tajs_camera_environment_test PRIVATE Tajs::Engine)
add_dependencies(tajs_camera_environment_test TajsEngineAssets tajs_tests_graphics_runtime)
add_test(NAME scene.camera_environment COMMAND tajs_camera_environment_test "$<TARGET_FILE_DIR:TajsEngine>/assets")

add_executable(tajs_camera_projection_test camera_projection.cpp)
target_link_libraries(tajs_camera_projection_test PRIVATE Tajs::Engine)
add_dependencies(tajs_camera_projection_test TajsEngineAssets tajs_tests_graphics_runtime)
add_test(NAME renderer.camera_projection COMMAND tajs_camera_projection_test "$<TARGET_FILE_DIR:TajsEngine>/assets")

add_executable(tajs_exr_image_test exr_image.cpp)
target_link_libraries(tajs_exr_image_test PRIVATE Tajs::Engine tajs_exr_decoder)
add_test(NAME platform.exr_images COMMAND tajs_exr_image_test)

add_executable(tajs_primitive_topology_test primitive_topology.cpp)
target_link_libraries(tajs_primitive_topology_test PRIVATE Tajs::Engine)
add_dependencies(tajs_primitive_topology_test TajsEngineAssets tajs_tests_graphics_runtime)
add_test(NAME renderer.primitive_topology COMMAND tajs_primitive_topology_test "$<TARGET_FILE_DIR:TajsEngine>/assets")

add_executable(tajs_hdr_assets_test hdr_assets.cpp)
target_link_libraries(tajs_hdr_assets_test PRIVATE Tajs::Engine tajs_exr_decoder)
add_dependencies(tajs_hdr_assets_test TajsEngineAssets tajs_tests_graphics_runtime)
add_test(NAME renderer.hdr_assets COMMAND tajs_hdr_assets_test "$<TARGET_FILE_DIR:TajsEngine>/assets" "${CMAKE_CURRENT_BINARY_DIR}/hdr-assets")

# WARP and hardware share finite device/driver resources. Concurrent renderer
# suites exceeded the unchanged 30-second fence deadline; the same cases pass
# sequentially. Keep CPU-only asset/ECS tests parallel without overlapping GPUs.
get_property(tajs_registered_tests DIRECTORY PROPERTY TESTS)
foreach(test IN LISTS tajs_registered_tests)
    if(test MATCHES "^(renderer|graphics)\\." OR test STREQUAL "ui.composition" OR
       test STREQUAL "scene.publication" OR test STREQUAL "scene.camera_environment" OR
       test STREQUAL "assets.native_storage")
        set_tests_properties(${test} PROPERTIES RESOURCE_LOCK graphics_device)
    endif()
endforeach()

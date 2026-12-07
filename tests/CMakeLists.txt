# Keep Debug test symbols without creating an incremental linker database per executable.
if(MSVC)
    add_link_options("$<$<CONFIG:Debug>:/INCREMENTAL:NO>")
endif()

set(tajs_lab_directory "${PROJECT_SOURCE_DIR}/projects/Lab")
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
add_test(NAME settings.typed_scopes COMMAND tajs_settings_test "${CMAKE_CURRENT_BINARY_DIR}/typed-settings")

add_executable(tajs_document_views_test document_views.cpp)
target_link_libraries(tajs_document_views_test PRIVATE Tajs::Engine)
add_test(NAME editor.document_views COMMAND tajs_document_views_test)

add_executable(tajs_content_browser_test content_browser.cpp ../editor/content_browser.cpp ../editor/scene_tools.cpp)
target_link_libraries(tajs_content_browser_test PRIVATE Tajs::Engine)
add_test(NAME editor.content_browser
    COMMAND tajs_content_browser_test "${CMAKE_CURRENT_BINARY_DIR}/content-browser"
)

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

add_test(NAME renderer.warp_capture
    COMMAND TajsEngine --warp --capture-dir "${CMAKE_CURRENT_BINARY_DIR}/captures"
)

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
target_link_libraries(tajs_textured_scene_test PRIVATE Tajs::Engine)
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
target_link_libraries(tajs_scene_units_test PRIVATE Tajs::Engine)
if(MSVC)
    target_compile_options(tajs_scene_units_test PRIVATE /W4 /permissive-)
endif()
add_test(NAME scene.units
    COMMAND tajs_scene_units_test "${CMAKE_CURRENT_BINARY_DIR}/scene-units"
)

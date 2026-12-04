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

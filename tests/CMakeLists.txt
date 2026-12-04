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

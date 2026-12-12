add_test(NAME renderer.hardware_capture
    COMMAND TajsEngine --open "${TAJS_RENDER_TEST_PROJECT}/Lab.tproject" --all-scenes --size 320x180
            --capture-dir "${CMAKE_CURRENT_BINARY_DIR}/captures")
set_tests_properties(renderer.hardware_capture PROPERTIES
    LABELS "workflow;renderer;gpu;hardware;offscreen;expensive" RESOURCE_LOCK graphics_device TIMEOUT 900)

# Keep software device checks separate from the hardware qualification suite.
foreach(case IN ITEMS RendererTextureSamplingGpu.BoundedDescriptors GraphicsRuntimeDiagnosticsGpu.RecordingRetainsOwner)
    add_test(NAME warp.${case} COMMAND TajsEngine --test --test-in-process --test-warp "--gtest_filter=${case}" --gtest_repeat=1)
    set_tests_properties(warp.${case} PROPERTIES
        LABELS "workflow;graphics;gpu;warp;smoke;offscreen;small" RESOURCE_LOCK graphics_device TIMEOUT 180
        FAIL_REGULAR_EXPRESSION "Running 0 tests")
endforeach()

if(TAJS_PACKAGED_WARP)
    add_test(NAME graphics.shader_model_6_8
        COMMAND "${CMAKE_COMMAND}" "-DENGINE=$<TARGET_FILE:TajsEngine>" "-DWARP_VERSION=${TAJS_WARP_VERSION}"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/packaged_warp.cmake")
else()
    add_test(NAME graphics.shader_model_6_8 COMMAND TajsEngine --graphics-info --warp)
endif()
set_tests_properties(graphics.shader_model_6_8 PROPERTIES
    LABELS "workflow;graphics;gpu;warp;smoke;offscreen;small" RESOURCE_LOCK graphics_device TIMEOUT 60)

add_test(NAME scene.property_authoring
    COMMAND "${CMAKE_COMMAND}" "-DENGINE=$<TARGET_FILE:TajsEngine>"
            "-DROOT=${CMAKE_CURRENT_BINARY_DIR}/property-authoring"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/property_authoring.cmake")
set_tests_properties(scene.property_authoring PROPERTIES LABELS "workflow;scene;cpu;small" TIMEOUT 120)

add_test(NAME assets.native_storage
    COMMAND "${CMAKE_COMMAND}" "-DENGINE=$<TARGET_FILE:TajsEngine>"
            "-DROOT=${CMAKE_CURRENT_BINARY_DIR}/native-storage"
            "-DFIXTURE=${TAJS_RENDER_TEST_PROJECT}/Sources/Textured.gltf"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/native_storage.cmake")
set_tests_properties(assets.native_storage PROPERTIES
    LABELS "workflow;assets;gpu;hardware;offscreen;expensive" RESOURCE_LOCK graphics_device TIMEOUT 900)

if(TAJS_INTERACTIVE_EDITOR_TESTS)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    function(tajs_desktop_workflow name timeout)
        add_test(NAME editor.${name}
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/${name}.py" "$<TARGET_FILE:TajsEngine>" ${ARGN})
        set_tests_properties(editor.${name} PROPERTIES
            LABELS "workflow;editor;gpu;hardware;desktop;interactive;expensive" RUN_SERIAL TRUE
            RESOURCE_LOCK graphics_device TIMEOUT "${timeout}")
    endfunction()
    tajs_desktop_workflow(content_keyboard_actions 240)
    tajs_desktop_workflow(toolkit_keybinds_and_scrub 240)
    tajs_desktop_workflow(cross_window_drag 240)
    tajs_desktop_workflow(first_project_save 240)
    tajs_desktop_workflow(material_pending_save 300)
    tajs_desktop_workflow(composition_authoring 240)
    tajs_desktop_workflow(hierarchy_creation 240)
    tajs_desktop_workflow(animation_keys 240)
    tajs_desktop_workflow(startup_level_selection 300)
    tajs_desktop_workflow(entity_authoring 240)
    tajs_desktop_workflow(environment_camera 300)
    tajs_desktop_workflow(primitive_authoring 300)
    tajs_desktop_workflow(renderer_authoring 480)
    tajs_desktop_workflow(multi_viewport 240)
    tajs_desktop_workflow(play_session 240 "$<TARGET_FILE:TajsPlayer>" "${TAJS_RENDER_TEST_PROJECT}/Lab.tproject")
    tajs_desktop_workflow(outdoor_clock 300)
    tajs_desktop_workflow(navigation_authoring 240)
    tajs_desktop_workflow(terrain_regions_editor 240)
    tajs_desktop_workflow(model_import_workflow 480)
    add_test(NAME ui.gallery
        COMMAND TajsEngine --ui-gallery --validate --ui-script "${CMAKE_CURRENT_SOURCE_DIR}/ui_gallery.tsv")
    set_tests_properties(ui.gallery PROPERTIES LABELS "workflow;ui;gpu;hardware;desktop;interactive"
        RUN_SERIAL TRUE RESOURCE_LOCK graphics_device TIMEOUT 120)
endif()

add_test(NAME renderer.hardware_capture
    COMMAND TajsEngine --open "${TAJS_RENDER_TEST_PROJECT}/Lab.tproject" --all-scenes --size 320x180
            --capture-dir "${CMAKE_CURRENT_BINARY_DIR}/captures")
set_tests_properties(renderer.hardware_capture PROPERTIES
    LABELS "workflow;renderer;gpu;hardware;offscreen;expensive;regression" RESOURCE_LOCK graphics_device TIMEOUT 900)

add_test(NAME graphics.shader_model_6_8 COMMAND TajsEngine --graphics-info)
set_tests_properties(graphics.shader_model_6_8 PROPERTIES
    LABELS "workflow;graphics;gpu;hardware;smoke;offscreen;small;regression" RESOURCE_LOCK graphics_device TIMEOUT 60)

add_test(NAME scene.property_authoring
    COMMAND "${CMAKE_COMMAND}" "-DENGINE=$<TARGET_FILE:TajsEngine>"
            "-DROOT=${CMAKE_CURRENT_BINARY_DIR}/property-authoring"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/property_authoring.cmake")
set_tests_properties(scene.property_authoring PROPERTIES LABELS "workflow;scene;cpu;small;regression" TIMEOUT 120)

add_test(NAME assets.native_storage
    COMMAND "${CMAKE_COMMAND}" "-DENGINE=$<TARGET_FILE:TajsEngine>"
            "-DROOT=${CMAKE_CURRENT_BINARY_DIR}/native-storage"
            "-DFIXTURE=${TAJS_RENDER_TEST_PROJECT}/Sources/Textured.gltf"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/native_storage.cmake")
set_tests_properties(assets.native_storage PROPERTIES
    LABELS "workflow;assets;gpu;hardware;offscreen;expensive;regression" RESOURCE_LOCK graphics_device TIMEOUT 900)

find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    add_test(NAME assets.import_reconciliation
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/import_reconciliation.py" "$<TARGET_FILE:TajsEngine>")
    set_tests_properties(assets.import_reconciliation PROPERTIES LABELS "workflow;assets;cpu;small;regression" TIMEOUT 120)
endif()

if(TAJS_INTERACTIVE_EDITOR_TESTS)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    set(long_desktop_workflows
        cross_window_drag
        material_pending_save
        import_review
        model_import_workflow
        multi_viewport
        renderer_authoring
        startup_level_selection
        terrain_regions_editor
        toolkit_keybinds_and_scrub
    )
    function(tajs_desktop_workflow name timeout)
        add_test(NAME editor.${name}
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/${name}.py" "$<TARGET_FILE:TajsEngine>" ${ARGN})
        set(labels workflow editor gpu hardware desktop interactive expensive regression)
        if(name IN_LIST long_desktop_workflows)
            list(APPEND labels long)
        endif()
        set_tests_properties(editor.${name} PROPERTIES
            LABELS "${labels}" RUN_SERIAL TRUE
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
    tajs_desktop_workflow(experiment 300)
    tajs_desktop_workflow(multi_viewport 240)
    tajs_desktop_workflow(play_session 240 "$<TARGET_FILE:TajsPlayer>" "${TAJS_RENDER_TEST_PROJECT}/Lab.tproject")
    tajs_desktop_workflow(play_threads 180 "${TAJS_RENDER_TEST_PROJECT}/Lab.tproject")
    tajs_desktop_workflow(outdoor_clock 300)
    tajs_desktop_workflow(navigation_authoring 240)
    tajs_desktop_workflow(terrain_regions_editor 240)
    tajs_desktop_workflow(import_review 480)
    tajs_desktop_workflow(model_import_workflow 480)
    tajs_desktop_workflow(queued_import_save 180)
    add_test(NAME ui.gallery
        COMMAND TajsEngine --ui-gallery --validate --ui-script "${CMAKE_CURRENT_SOURCE_DIR}/ui_gallery.tsv")
    set_tests_properties(ui.gallery PROPERTIES LABELS "workflow;ui;gpu;hardware;desktop;interactive;regression"
        RUN_SERIAL TRUE RESOURCE_LOCK graphics_device TIMEOUT 120)
endif()

add_test(NAME renderer.warp_capture
    COMMAND TajsEngine --warp --capture-dir "${CMAKE_CURRENT_BINARY_DIR}/captures"
)

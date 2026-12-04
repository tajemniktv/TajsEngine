cmake_minimum_required(VERSION 4.4)
project(TajsEngine LANGUAGES CXX)

add_executable(TajsEngine
    editor/main.cpp
    engine/graphics/d3d12/device.cpp
    engine/graphics/shaders/compile.cpp
    engine/platform/png.cpp
    engine/platform/window.cpp
    engine/renderer/frame/renderer.cpp
    engine/renderer/geometry/scene.cpp
)
target_compile_features(TajsEngine PRIVATE cxx_std_23)
target_include_directories(TajsEngine PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(TajsEngine PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(TajsEngine PRIVATE d3d12 dxgi d3dcompiler comdlg32 ole32 windowscodecs)
if(MSVC)
    target_compile_options(TajsEngine PRIVATE /W4 /permissive-)
endif()

set(viewer_assets
    "${CMAKE_CURRENT_SOURCE_DIR}/editor/scenes/courtyard.scene"
    "${CMAKE_CURRENT_SOURCE_DIR}/editor/scenes/fixture.scene"
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/frame/frame.hlsli"
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/frame/lighting.hlsl"
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/frame/preview.hlsl"
    "${CMAKE_CURRENT_SOURCE_DIR}/engine/renderer/shadows/shadow.hlsl"
)
add_custom_target(TajsEngineAssets
    COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:TajsEngine>/assets"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${viewer_assets} "$<TARGET_FILE_DIR:TajsEngine>/assets"
    VERBATIM
)
add_dependencies(TajsEngine TajsEngineAssets)

install(TARGETS TajsEngine RUNTIME DESTINATION .)
install(FILES ${viewer_assets} DESTINATION assets)

include(CTest)
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()

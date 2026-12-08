execute_process(
    COMMAND "${capturer}" "${assets}" "${output}"
    COMMAND_ERROR_IS_FATAL ANY
)

file(READ "${output}/capture.json" report)

function(expect expected)
    string(JSON actual GET "${report}" ${ARGN})
    if(NOT actual STREQUAL expected)
        message(FATAL_ERROR "${ARGN}: expected '${expected}', got '${actual}'")
    endif()
endfunction()

expect("1" schema_version)
expect("success" status)
expect("ray_traced_shadows" scenes 0 captures 0 providers visibility requested)
expect("hard_shadows" scenes 0 captures 0 providers visibility effective)
expect("ray_scene_unavailable" scenes 0 captures 0 providers visibility fallback)
expect("camera_surfaces" scenes 0 captures 0 providers primary effective)
expect("composited_scene_radiance" scenes 0 captures 0 linear_product)
expect("OFF" scenes 0 captures 0 path_denoising)
expect("ON" scenes 0 captures 0 stages shadow executed)
expect("OFF" scenes 0 captures 0 stages culling executed)
string(JSON culling_time_type TYPE "${report}" scenes 0 captures 0 stages culling milliseconds)
if(NOT culling_time_type STREQUAL "NULL")
    message(FATAL_ERROR "Disabled culling must have a null GPU duration")
endif()

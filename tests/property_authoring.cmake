file(MAKE_DIRECTORY "${ROOT}")
set(scene "${ROOT}/source.scene")
set(edited "${ROOT}/edited.scene")
set(reset "${ROOT}/reset.scene")
file(WRITE "${scene}" [=[
camera 0 1 -5 0 0.5 0
light -0.6 0.8 -0.5
box 0 0.5 0 1 1 1 0.5 0.5 0.5 "Target" id 42
]=])

function(check_output output needle)
    string(FIND "${output}" "${needle}" index)
    if(index EQUAL -1)
        message(FATAL_ERROR "Missing '${needle}' in: ${output}")
    endif()
endfunction()

execute_process(COMMAND "${ENGINE}" --list-properties
    COMMAND_ERROR_IS_FATAL ANY OUTPUT_VARIABLE properties)
check_output("${properties}" "transform.position.x\tnumber\tm\tfalse")
check_output("${properties}" "material.attenuation_color\tlinear_rgb\t-\ttrue")

execute_process(COMMAND "${ENGINE}" --scene "${scene}"
    --set-property 42 name "A new name"
    --set-property 42 transform.position.x "125 cm"
    --set-property 42 material.thickness_m "25 mm"
    --set-property 42 material.attenuation_color "1, 0.5, 0.25"
    --set-property 42 material.unlit true
    --set-roughness 42 0.25
    --save-scene "${edited}" COMMAND_ERROR_IS_FATAL ANY)
file(READ "${edited}" output)
check_output("${output}" "box 1.25 ")
check_output("${output}" "\"A new name\"")
check_output("${output}" "surface 0.25")
check_output("${output}" "attenuation_color 1 0.5 0.25")
check_output("${output}" "thickness_m 0.025")
check_output("${output}" "unlit true")

execute_process(COMMAND "${ENGINE}" --scene "${edited}" --reset-property 42 material.thickness_m
    --save-scene "${reset}" COMMAND_ERROR_IS_FATAL ANY)
file(READ "${reset}" output)
if(output MATCHES "thickness_m")
    message(FATAL_ERROR "The override survived a reset: ${output}")
endif()

file(SHA256 "${edited}" before)
execute_process(COMMAND "${ENGINE}" --scene "${edited}" --set-property 42 name "Must not persist"
    --set-property 42 material.ior 0.5 --save-scene "${edited}" RESULT_VARIABLE result ERROR_VARIABLE error)
if(result EQUAL 0)
    message(FATAL_ERROR "The invalid IOR was accepted.")
endif()
check_output("${error}" "Entity 42 property 'material.ior'")
file(SHA256 "${edited}" after)
if(NOT before STREQUAL after)
    message(FATAL_ERROR "A rejected batch changed the destination.")
endif()

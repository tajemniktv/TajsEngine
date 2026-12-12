file(MAKE_DIRECTORY "${ROOT}")
string(RANDOM LENGTH 12 ALPHABET 0123456789abcdef run_id)
set(project "${ROOT}/${run_id}/Authoring.tproject")
set(level "${ROOT}/${run_id}/Content/Scenes/Main.tscene")
set(edited "${ROOT}/${run_id}/Content/Scenes/Edited.tscene")

function(check_output output needle)
    string(FIND "${output}" "${needle}" index)
    if(index EQUAL -1)
        message(FATAL_ERROR "Missing '${needle}' in: ${output}")
    endif()
endfunction()

execute_process(COMMAND "${ENGINE}" --list-properties
    COMMAND_ERROR_IS_FATAL ANY OUTPUT_VARIABLE properties)
check_output("${properties}" "transform.position.x\tnumber\tm\tfalse")
check_output("${properties}" "transform.scale.x\tnumber\t-\tfalse")
check_output("${properties}" "transform.rotation.z\tnumber\tdegrees\tfalse")
check_output("${properties}" "static_mesh.collision_enabled\tboolean\t-\ttrue")
check_output("${properties}" "camera.fov\tnumber\tdegrees\tfalse")
check_output("${properties}" "light.range\tnumber\tm\tfalse")
if(properties MATCHES "static_mesh\\.scale|light\\.direction")
    message(FATAL_ERROR "Component-local pose properties should not be listed.")
endif()

execute_process(COMMAND "${ENGINE}" --project "${project}" --init-project "Property authoring"
    COMMAND_ERROR_IS_FATAL ANY)
file(READ "${level}" document)
file(SHA256 "${level}" original_level_hash)
string(JSON original_level_id GET "${document}" id)
string(JSON camera GET "${document}" payload settings active_camera)

execute_process(COMMAND "${ENGINE}" --open "${run_id}/Content/Scenes/Main.tscene"
    --set-property "${camera}" name "A new name"
    --set-property "${camera}" transform.position.x "125 cm"
    --set-property "${camera}" transform.scale.x "2"
    --set-property "${camera}" transform.rotation.z "90"
    --set-property "${camera}" camera.fov "41"
    --save-scene "${run_id}/Content/Scenes/Edited.tscene" WORKING_DIRECTORY "${ROOT}" COMMAND_ERROR_IS_FATAL ANY)
file(READ "${edited}" document)
file(SHA256 "${level}" source_level_hash)
string(JSON edited_level_id GET "${document}" id)
if(NOT source_level_hash STREQUAL original_level_hash OR edited_level_id STREQUAL original_level_id)
    message(FATAL_ERROR "Saving edits to a new path must fork the Scene identity and leave the source intact.")
endif()
string(JSON entity_count LENGTH "${document}" payload graph entities)
math(EXPR last_index "${entity_count} - 1")
foreach(index RANGE ${last_index})
    string(JSON id GET "${document}" payload graph entities ${index} id)
    if(id STREQUAL camera)
        set(entity_index "${index}")
    endif()
endforeach()
if(NOT DEFINED entity_index)
    message(FATAL_ERROR "The save lost the active camera entity.")
endif()
string(JSON name GET "${document}" payload graph entities ${entity_index} name)
string(JSON x GET "${document}" payload graph entities ${entity_index} position 0)
string(JSON rotated_x_axis_y GET "${document}" payload graph entities ${entity_index} basis 0 1)
string(JSON fov GET "${document}" payload graph entities ${entity_index} components camera vertical_fov_degrees)
if(NOT name STREQUAL "A new name" OR NOT x EQUAL 1.25)
    message(FATAL_ERROR "Expected the saved name and position in meters.")
endif()
if(NOT rotated_x_axis_y GREATER 1.999 OR NOT rotated_x_axis_y LESS 2.001 OR NOT fov EQUAL 41)
    message(FATAL_ERROR "Expected scale and rotation in the same entity basis and FOV in the Camera component.")
endif()

file(SHA256 "${edited}" before)
execute_process(COMMAND "${ENGINE}" --open "${edited}" --set-property "${camera}" name "Must not persist"
    --set-property "${camera}" transform.position.y "2 widgets" --save-scene "${edited}"
    RESULT_VARIABLE result ERROR_VARIABLE error)
if(result EQUAL 0)
    message(FATAL_ERROR "The invalid distance was accepted.")
endif()
check_output("${error}" "Entity ${camera} property 'transform.position.y'")
file(SHA256 "${edited}" after)
if(NOT before STREQUAL after)
    message(FATAL_ERROR "A rejected batch changed the destination.")
endif()

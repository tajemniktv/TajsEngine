file(MAKE_DIRECTORY "${ROOT}")
set(source "${ROOT}/fixture.gltf")
set(database "${ROOT}/fixture.tajsassets")
set(scene "${ROOT}/native.scene")
set(output "${ROOT}/edited.scene")
set(removed_source "${ROOT}/source-moved.gltf")
file(REMOVE "${database}" "${removed_source}")
file(COPY_FILE "${FIXTURE}" "${source}")

execute_process(COMMAND "${ENGINE}" --asset-db "${database}" --import-asset "${source}" --list-assets
    COMMAND_ERROR_IS_FATAL ANY OUTPUT_VARIABLE imported)
string(REGEX MATCH "imported\t([0-9a-f-]+)" imported_line "${imported}")
set(prefab "${CMAKE_MATCH_1}")
string(REGEX MATCH "([0-9a-f-]+)\tMaterial\t" material_line "${imported}")
set(material "${CMAKE_MATCH_1}")
if(prefab STREQUAL "" OR material STREQUAL "" OR NOT imported MATCHES "\tStatic Mesh\t" OR NOT imported MATCHES "\tTexture 2D\t")
    message(FATAL_ERROR "glTF import did not produce native mesh, material, texture and prefab records.")
endif()

execute_process(COMMAND "${ENGINE}" --asset-db "${database}" --set-asset-property "${material}" roughness 0.25
    COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${ENGINE}" --asset-db "${database}" --import-asset "${source}" --list-assets
    COMMAND_ERROR_IS_FATAL ANY OUTPUT_VARIABLE reimported)
if(NOT reimported MATCHES "imported\t${prefab}" OR NOT reimported MATCHES "${material}\tMaterial\t[^\r\n\t]+\t2\t")
    message(FATAL_ERROR "Reimport changed a persistent ID or overwrote the material edit.")
endif()

execute_process(COMMAND "${ENGINE}" --asset-db "${database}" --place-asset "${prefab}" --save-scene "${scene}"
    COMMAND_ERROR_IS_FATAL ANY)
file(RENAME "${source}" "${removed_source}")
execute_process(COMMAND "${ENGINE}" --scene "${scene}" --set-property 2 material.roughness 0.65 --save-scene "${output}"
    COMMAND_ERROR_IS_FATAL ANY)
file(READ "${output}" persisted)
string(REGEX MATCHALL "native_mesh [0-9a-f-]+[^\r\n]*parent 1" placements "${persisted}")
list(LENGTH placements count)
if(NOT count EQUAL 2 OR NOT persisted MATCHES "asset_database \"fixture.tajsassets\"")
    message(FATAL_ERROR "A placed prefab lost its shared native mesh instances or portable database link.")
endif()
file(REMOVE "${database}" "${scene}" "${output}" "${removed_source}")

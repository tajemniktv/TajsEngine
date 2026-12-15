# Root UAVs carry no bounds or stride. Check the actual DXIL layout, including
# lowered Slang bools, for both producer and consumer before packaging.
execute_process(COMMAND "${DXC}" -dumpbin "${SHADER}" OUTPUT_VARIABLE dxil COMMAND_ERROR_IS_FATAL ANY)
file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/../engine/renderer/frame/frame_layout.h" contract
    REGEX "constexpr +unsigned +evaluated_material_stride += +[0-9]+U;")
string(REGEX MATCH "[0-9]+" stride "${contract}")
if(NOT stride OR NOT dxil MATCHES "resource: StructuredBuffer<stride=${stride}>" OR
   NOT dxil MATCHES "resource: RWStructuredBuffer<stride=${stride}>")
    message(FATAL_ERROR "Evaluated material layout differs from the native allocation in ${SHADER}")
endif()

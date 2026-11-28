add_executable(fvrctl fvrctl/main.cpp)

target_include_directories(fvrctl SYSTEM PRIVATE ${FRAGMENTS_THIRD_PARTY}/openvr/headers)
target_link_libraries(fvrctl PRIVATE ${FRAGMENTS_THIRD_PARTY}/openvr/lib/win64/openvr_api.lib)

set(FRAGMENTS_TOOLS_DIR ${CMAKE_SOURCE_DIR}/bin)
set_target_properties(fvrctl PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${FRAGMENTS_TOOLS_DIR})

add_custom_command(TARGET fvrctl POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${FRAGMENTS_THIRD_PARTY}/openvr/bin/win64/openvr_api.dll
        ${FRAGMENTS_TOOLS_DIR}/openvr_api.dll)

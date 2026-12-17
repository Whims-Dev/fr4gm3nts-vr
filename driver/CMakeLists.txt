add_library(driver_fragments SHARED
    src/driver_main.cpp
    src/device_provider.cpp
    src/hmd_device.cpp
    src/controller_device.cpp
    src/hand_skeleton.cpp
    src/audio_bridge.cpp
    src/live_settings.cpp
    src/vrchat_osc.cpp
    src/frame_sink.cpp
    src/direct_mode.cpp
    src/virtual_display.cpp
    src/network_server.cpp
    src/video_encoder.cpp
    src/nvenc_encoder.cpp
    src/amf_encoder.cpp
    src/preview_window.cpp
    src/vsync_clock.cpp
    src/crash_report.cpp
)

target_include_directories(driver_fragments SYSTEM PRIVATE
    ${FRAGMENTS_THIRD_PARTY}/openvr/headers
    ${FRAGMENTS_THIRD_PARTY}/nv-codec-headers/include
    ${FRAGMENTS_THIRD_PARTY}/amf/amf/public/include
)
target_include_directories(driver_fragments PRIVATE src ${CMAKE_SOURCE_DIR}/protocol)

target_compile_definitions(driver_fragments PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _WIN32_WINNT=0x0A00
)

if(MSVC)
    target_compile_options(driver_fragments PRIVATE /W4 /permissive- /utf-8 /Brepro)
    # The same source must give the same file: an update whose driver is byte for byte the installed one
    # goes in without closing SteamVR (tools/live_files.h). Incremental linking would break that.
    target_link_options(driver_fragments PRIVATE /Brepro /INCREMENTAL:NO)
    # (an existing .pdb has a counter that goes up with every link, and the DLL holds a copy of it)
    add_custom_command(TARGET driver_fragments PRE_LINK
        COMMAND ${CMAKE_COMMAND} -E rm -f $<TARGET_PDB_FILE:driver_fragments>)
endif()

target_link_libraries(driver_fragments PRIVATE d3d11 dxgi d3dcompiler winmm ws2_32 ole32 dbghelp shell32)

# SteamVR loads drivers from <driver>/bin/win64/driver_<name>.dll
set_target_properties(driver_fragments PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${FRAGMENTS_DRIVER_PACKAGE}/bin/win64
    RUNTIME_OUTPUT_DIRECTORY_DEBUG ${FRAGMENTS_DRIVER_PACKAGE}/bin/win64
    RUNTIME_OUTPUT_DIRECTORY_RELEASE ${FRAGMENTS_DRIVER_PACKAGE}/bin/win64
    RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${FRAGMENTS_DRIVER_PACKAGE}/bin/win64
    PREFIX ""
)

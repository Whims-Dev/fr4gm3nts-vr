add_executable(fvrctl fvrctl/main.cpp)

target_include_directories(fvrctl SYSTEM PRIVATE ${FRAGMENTS_THIRD_PARTY}/openvr/headers)
target_link_libraries(fvrctl PRIVATE ${FRAGMENTS_THIRD_PARTY}/openvr/lib/win64/openvr_api.lib)

set(FRAGMENTS_TOOLS_DIR ${CMAKE_SOURCE_DIR}/bin)
set_target_properties(fvrctl PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${FRAGMENTS_TOOLS_DIR})

add_custom_command(TARGET fvrctl POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${FRAGMENTS_THIRD_PARTY}/openvr/bin/win64/openvr_api.dll
        ${FRAGMENTS_TOOLS_DIR}/openvr_api.dll)

# Settings panel: SteamVR dashboard tab (and --desktop window). Built next to the driver
# DLL, which starts it whenever SteamVR starts.
set(IMGUI_DIR ${FRAGMENTS_THIRD_PARTY}/imgui)

# Lua 5.4, for add-on scripts (see addons/README.md). The library only.
file(GLOB LUA_SOURCES ${FRAGMENTS_THIRD_PARTY}/lua/src/*.c)
add_library(lua54 STATIC ${LUA_SOURCES})
target_include_directories(lua54 PUBLIC ${FRAGMENTS_THIRD_PARTY}/lua/src)
target_compile_definitions(lua54 PRIVATE _CRT_SECURE_NO_WARNINGS)
set(FVR_SETTINGS_SOURCES # see fvr_settings/panel.h for what each file holds
    fvr_settings/main.cpp
    fvr_settings/common.cpp
    fvr_settings/widgets.cpp
    fvr_settings/panel.cpp
    fvr_settings/page_fixes.cpp
    fvr_settings/page_setup.cpp
    fvr_settings/page_overview.cpp
    fvr_settings/page_settings.cpp
    fvr_settings/files.cpp
    fvr_settings/keys.cpp
    fvr_settings/thumbs.cpp
fvr_settings/discord_voice.cpp
    fvr_settings/youtube.cpp
    fvr_settings/page_playspace.cpp
    fvr_settings/page_watch.cpp
    fvr_settings/page_gadgets.cpp
    fvr_settings/page_addons.cpp
    fvr_settings/page_debug.cpp
    fvr_settings/page_notifications.cpp
    fvr_settings/alerts.cpp
    fvr_settings/hud.cpp
    fvr_settings/sky.cpp
    fvr_settings/moves.cpp
    fvr_settings/desk.cpp
    fvr_settings/desk_test.cpp
    fvr_settings/wrist.cpp
    fvr_settings/render.cpp
    fvr_settings/overlay.cpp
    fvr_settings/overlay_input.cpp
    fvr_settings/screenshot.cpp
    fvr_settings/desktop.cpp
    fvr_settings/vrview.cpp
    fvr_settings/restart.cpp
    fvr_settings/addons.cpp
    fvr_settings/media.cpp
    fvr_settings/lyrics.cpp
    fvr_settings/perf.cpp
    fvr_settings/updater.cpp
    fvr_settings/netutil.cpp
    fvr_settings/notify.cpp
    fvr_settings/store.cpp
    fvr_settings/playspace.cpp
    fvr_settings/soundboard.cpp
    fvr_settings/stems.cpp
    fvr_settings/appvolume.cpp
    fvr_settings/osc_copy.cpp
    fvr_settings/dock.cpp
    fvr_settings/photo.cpp
    fvr_settings/gifrec.cpp
    fvr_settings/caption.cpp
    fvr_settings/emoji_font.cpp)
add_executable(fvr_settings WIN32
    ${FVR_SETTINGS_SOURCES}
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/backends/imgui_impl_dx11.cpp
    ${IMGUI_DIR}/backends/imgui_impl_win32.cpp
)
target_include_directories(fvr_settings SYSTEM PRIVATE
    ${FRAGMENTS_THIRD_PARTY}/openvr/headers ${IMGUI_DIR} ${IMGUI_DIR}/backends)
target_include_directories(fvr_settings PRIVATE ${CMAKE_SOURCE_DIR}/protocol)
# Discord voice (discord_voice.h) is for the developer's own build only: it needs a Discord app of your own, and
# Discord only lets approved apps (or up to 50 testers) use its local connection. Off for releases;
# scripts\build.ps1 -Discord turns it on, and scripts\make_installer.ps1 refuses a panel built with it.
option(FVR_DISCORD "Build the settings panel with Discord voice (personal builds only)" OFF)
target_compile_definitions(fvr_settings PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS
    FVR_DISCORD=$<BOOL:${FVR_DISCORD}>
    IMGUI_USE_WCHAR32) # emoji are past U+FFFF: 16-bit ImWchar dropped them (names, notifications, Discord)
if(MSVC) # our own files only: ImGui keeps its default warning level
    set_source_files_properties(${FVR_SETTINGS_SOURCES} PROPERTIES COMPILE_OPTIONS "/W4")
endif()
target_link_libraries(fvr_settings PRIVATE lua54 d3d11 dxgi d3dcompiler dbghelp dwmapi windowscodecs ole32 pdh shell32 windowsapp winhttp ws2_32 iphlpapi bcrypt mfplat mfreadwrite mfuuid winmm version
    ${FRAGMENTS_THIRD_PARTY}/openvr/lib/win64/openvr_api.lib)
set(FVR_SETTINGS_DIR ${FRAGMENTS_DRIVER_PACKAGE}/bin/win64)
set_target_properties(fvr_settings PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${FVR_SETTINGS_DIR}
    RUNTIME_OUTPUT_DIRECTORY_DEBUG ${FVR_SETTINGS_DIR}
    RUNTIME_OUTPUT_DIRECTORY_RELEASE ${FVR_SETTINGS_DIR}
    RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${FVR_SETTINGS_DIR})
add_custom_command(TARGET fvr_settings POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${FRAGMENTS_THIRD_PARTY}/openvr/bin/win64/openvr_api.dll ${FVR_SETTINGS_DIR}/openvr_api.dll
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${CMAKE_CURRENT_SOURCE_DIR}/fvr_settings/icon.png ${FVR_SETTINGS_DIR}/fvr_settings_icon.png
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${CMAKE_CURRENT_SOURCE_DIR}/fvr_settings/logo.png ${FVR_SETTINGS_DIR}/fvr_settings_logo.png
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${CMAKE_CURRENT_SOURCE_DIR}/fvr_settings/burst.wav ${FVR_SETTINGS_DIR}/fvr_settings_burst.wav
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        ${CMAKE_SOURCE_DIR}/addons ${FVR_SETTINGS_DIR}/addons)

# Voice Lab: the voice changer on the desktop (any mic, live and recorded playback). Next to the panel, no SteamVR needed.
enable_language(RC)
add_executable(fvr_voicelab WIN32
    fvr_voicelab/main.cpp
    fvr_voicelab/audio.cpp
    fvr_voicelab/voicelab.rc
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/backends/imgui_impl_dx11.cpp
    ${IMGUI_DIR}/backends/imgui_impl_win32.cpp
)
target_include_directories(fvr_voicelab SYSTEM PRIVATE ${IMGUI_DIR} ${IMGUI_DIR}/backends)
target_include_directories(fvr_voicelab PRIVATE ${CMAKE_SOURCE_DIR}/protocol)
target_compile_definitions(fvr_voicelab PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
if(MSVC)
    set_source_files_properties(fvr_voicelab/main.cpp fvr_voicelab/audio.cpp PROPERTIES COMPILE_OPTIONS "/W4;/utf-8")
endif()
target_link_libraries(fvr_voicelab PRIVATE d3d11 dxgi dwmapi windowscodecs ole32 shell32 comdlg32)
set_target_properties(fvr_voicelab PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${FVR_SETTINGS_DIR}
    RUNTIME_OUTPUT_DIRECTORY_DEBUG ${FVR_SETTINGS_DIR}
    RUNTIME_OUTPUT_DIRECTORY_RELEASE ${FVR_SETTINGS_DIR}
    RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${FVR_SETTINGS_DIR})

# Encoder test: same encoder classes as the driver, no SteamVR needed. Sits next to the
# driver so it ships with it (a friend with an AMD card can run it and send the log).
set(DRIVER_SRC ${CMAKE_SOURCE_DIR}/driver/src)
add_executable(fvr_enctest
    fvr_enctest/main.cpp
    ${DRIVER_SRC}/video_encoder.cpp
    ${DRIVER_SRC}/nvenc_encoder.cpp
    ${DRIVER_SRC}/amf_encoder.cpp
)
target_include_directories(fvr_enctest PRIVATE ${DRIVER_SRC})
target_include_directories(fvr_enctest SYSTEM PRIVATE
    ${FRAGMENTS_THIRD_PARTY}/nv-codec-headers/include ${FRAGMENTS_THIRD_PARTY}/amf/amf/public/include)
target_compile_definitions(fvr_enctest PRIVATE FVR_LOG_CONSOLE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
if(MSVC)
    target_compile_options(fvr_enctest PRIVATE /W4 /permissive- /utf-8)
endif()
target_link_libraries(fvr_enctest PRIVATE d3d11 dxgi)
set_target_properties(fvr_enctest PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${FVR_SETTINGS_DIR}
    RUNTIME_OUTPUT_DIRECTORY_DEBUG ${FVR_SETTINGS_DIR}
    RUNTIME_OUTPUT_DIRECTORY_RELEASE ${FVR_SETTINGS_DIR}
    RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${FVR_SETTINGS_DIR})

# Installer wizard: build\installer\base\fvr_setup.exe; scripts\make_installer.ps1 appends the files to install.
enable_language(RC)
add_executable(fvr_setup WIN32
    fvr_setup/main.cpp
    fvr_setup/fvr_setup.rc
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/backends/imgui_impl_dx11.cpp
    ${IMGUI_DIR}/backends/imgui_impl_win32.cpp
)
target_include_directories(fvr_setup SYSTEM PRIVATE ${IMGUI_DIR} ${IMGUI_DIR}/backends)
target_compile_definitions(fvr_setup PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(fvr_setup PRIVATE d3d11 dxgi d3dcompiler dwmapi windowscodecs ole32 shell32 shlwapi advapi32 user32 iphlpapi ws2_32 setupapi newdev wintrust)
set_target_properties(fvr_setup PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/build/installer/base
    RUNTIME_OUTPUT_DIRECTORY_DEBUG ${CMAKE_SOURCE_DIR}/build/installer/base
    RUNTIME_OUTPUT_DIRECTORY_RELEASE ${CMAKE_SOURCE_DIR}/build/installer/base
    RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${CMAKE_SOURCE_DIR}/build/installer/base)

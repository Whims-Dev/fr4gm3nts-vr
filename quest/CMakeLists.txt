cmake_minimum_required(VERSION 3.20)
project(FragmentsVRQuest LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(REPO_ROOT ${CMAKE_SOURCE_DIR}/..)
set(OPENXR_AAR ${REPO_ROOT}/third_party/openxr/aar)

add_library(native_app_glue STATIC ${ANDROID_NDK}/sources/android/native_app_glue/android_native_app_glue.c)
target_include_directories(native_app_glue PUBLIC ${ANDROID_NDK}/sources/android/native_app_glue)

add_library(openxr_loader SHARED IMPORTED)
set_target_properties(openxr_loader PROPERTIES
    IMPORTED_LOCATION ${OPENXR_AAR}/prefab/modules/openxr_loader/libs/android.${ANDROID_ABI}/libopenxr_loader.so
    INTERFACE_INCLUDE_DIRECTORIES ${OPENXR_AAR}/prefab/modules/headers/include)

add_library(fragments SHARED
    src/main.cpp
    src/app_log.cpp
    src/audio.cpp
    src/controllers.cpp
    src/face_tracking.cpp
    src/net_client.cpp
    src/video_decoder.cpp
    src/renderer.cpp
)
target_include_directories(fragments PRIVATE src ${REPO_ROOT}/protocol)
target_compile_options(fragments PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)
target_link_libraries(fragments PRIVATE
    native_app_glue openxr_loader
    android log EGL GLESv3 mediandk nativewindow aaudio)
# NativeActivity looks this symbol up by name; keep the linker from dropping it.
target_link_options(fragments PRIVATE -u ANativeActivity_onCreate)

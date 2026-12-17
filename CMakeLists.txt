cmake_minimum_required(VERSION 3.20)
project(FragmentsVR LANGUAGES CXX C) # C: Lua, for settings panel add-ons

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Static CRT so the driver DLL has no runtime dependencies inside vrserver.exe.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set(FRAGMENTS_THIRD_PARTY ${CMAKE_SOURCE_DIR}/third_party)
set(FRAGMENTS_DRIVER_PACKAGE ${CMAKE_SOURCE_DIR}/driver_package/fragments)

add_subdirectory(driver)
add_subdirectory(tools)

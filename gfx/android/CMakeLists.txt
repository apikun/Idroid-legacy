cmake_minimum_required(VERSION 3.22)
project(gfx_audit C CXX)

# The audit harness + the Android bridge. The rest of the gfx module
# (software GLES subset, EAGL layer) is the sandbox-side reference; on a
# device the REAL GLES driver is used instead.
add_library(gfx_audit SHARED
    gfx_device_audit.cpp
    ../gfx_android.cpp
    ../touch.cpp)

target_include_directories(gfx_audit PRIVATE ..)
target_compile_options(gfx_audit PRIVATE -std=c++17 -Wall -Wextra)

find_library(log-lib log)
find_library(egl-lib EGL)
find_library(glesv2-lib GLESv2)
find_library(android-lib android)

target_link_libraries(gfx_audit
    ${egl-lib} ${glesv2-lib} ${android-lib} ${log-lib})

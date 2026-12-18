cmake_minimum_required(VERSION 3.18)
project(lfs_android_native LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

get_filename_component(LFS_RUNTIME_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../../../runtime" ABSOLUTE)

add_library(unicorn_static STATIC IMPORTED)
set_target_properties(unicorn_static PROPERTIES
    IMPORTED_LOCATION "${UNICORN_ARM64_DIR}/libunicorn-static.a"
    INTERFACE_INCLUDE_DIRECTORIES "${UNICORN_INCLUDE_DIR}"
)
add_library(unicorn_x86 STATIC IMPORTED)
set_target_properties(unicorn_x86 PROPERTIES
    IMPORTED_LOCATION "${UNICORN_ARM64_DIR}/libx86_64-softmmu.a"
)
add_library(unicorn_common STATIC IMPORTED)
set_target_properties(unicorn_common PROPERTIES
    IMPORTED_LOCATION "${UNICORN_ARM64_DIR}/libunicorn-common.a"
)

add_subdirectory("${LFS_RUNTIME_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/lfs_runtime")
target_link_libraries(lfs_core PUBLIC unicorn_static unicorn_x86 unicorn_common)

add_library(lfs_runtime SHARED
    jni_bridge.cpp
    installer_jni.cpp
    android_audio_aaudio.cpp
    crash_handler.cpp
)

target_include_directories(lfs_runtime PRIVATE
    "${LFS_RUNTIME_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}"
)

if(NOT DEFINED LFS_ANDROID_VERSION)
    set(LFS_ANDROID_VERSION "1.0.0-alpha")
endif()
if(NOT DEFINED LFS_ANDROID_VERSION_CODE)
    set(LFS_ANDROID_VERSION_CODE 13)
endif()

target_compile_definitions(lfs_runtime PRIVATE
    LFS_ANDROID_VERSION="${LFS_ANDROID_VERSION}"
    LFS_ANDROID_VERSION_CODE=${LFS_ANDROID_VERSION_CODE}
)

target_link_libraries(lfs_runtime PRIVATE
    lfs_core
    unicorn_static
    unicorn_x86
    unicorn_common
    EGL
    GLESv3
    aaudio
    android
    log
    m
)

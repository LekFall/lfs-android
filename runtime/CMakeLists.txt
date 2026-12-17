cmake_minimum_required(VERSION 3.18)
project(lfs_runtime LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(lfs_core STATIC
    src/memory.cpp
    src/thunks.cpp
    src/cpu_unicorn.cpp
    src/pe_loader.cpp
    src/win32_kernel32.cpp
    src/win32_user32.cpp
    src/win32_gdi32.cpp
    src/win32_misc.cpp
    src/hlsl_to_glsl.cpp
    src/d3d9_gles3.cpp
    src/d3dx9.cpp
    src/dinput8.cpp
    src/dsound8.cpp
    src/config_migrator.cpp
    src/nsis_extract.cpp
    third_party/lzma/LzmaDec.c
    src/runtime.cpp
)

target_include_directories(lfs_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party
)

if(ANDROID)
    # On Android, Unicorn is built/linked via the Android CMakeLists.txt
    target_link_libraries(lfs_core PUBLIC log android EGL GLESv3 aaudio)
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(EGL REQUIRED egl)
    pkg_check_modules(GLES REQUIRED glesv2)

    set(LOCAL_UNICORN_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../work/build/unicorn-linux")
    set(LOCAL_UNICORN_INC "${CMAKE_CURRENT_SOURCE_DIR}/../work/third_party/unicorn/include")
    if(EXISTS "${LOCAL_UNICORN_DIR}/libunicorn-static.a")
        message(STATUS "Using patched local Unicorn static libraries from: ${LOCAL_UNICORN_DIR}")
        set(UNICORN_INCLUDE_DIRS "${LOCAL_UNICORN_INC}")
        set(UNICORN_LIBRARIES
            "${LOCAL_UNICORN_DIR}/libunicorn-static.a"
            "${LOCAL_UNICORN_DIR}/libx86_64-softmmu.a"
            "${LOCAL_UNICORN_DIR}/libunicorn-common.a"
        )
    else()
        pkg_check_modules(UNICORN REQUIRED unicorn)
    endif()

    target_include_directories(lfs_core PUBLIC ${UNICORN_INCLUDE_DIRS} ${EGL_INCLUDE_DIRS} ${GLES_INCLUDE_DIRS})
    target_link_libraries(lfs_core PUBLIC ${UNICORN_LIBRARIES} ${EGL_LIBRARIES} ${GLES_LIBRARIES} pthread dl m)

    add_executable(test_core tests/test_core.cpp)
    target_link_libraries(test_core PRIVATE lfs_core)

    add_executable(test_boot tests/test_boot.cpp)
    target_link_libraries(test_boot PRIVATE lfs_core)

    add_executable(test_shaders tests/test_shaders.cpp)
    target_link_libraries(test_shaders PRIVATE lfs_core)

    add_executable(test_d3d9_modes tests/test_d3d9_modes.cpp)
    target_link_libraries(test_d3d9_modes PRIVATE lfs_core)

    add_executable(test_nsis tests/test_nsis.cpp)
    target_link_libraries(test_nsis PRIVATE lfs_core)
    target_compile_definitions(test_nsis PRIVATE TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data")

    add_executable(nsis_extract_cli tools/nsis_extract_cli.cpp)
    target_link_libraries(nsis_extract_cli PRIVATE lfs_core)

    add_executable(lfs_runner src/main_linux.cpp)
    target_link_libraries(lfs_runner PRIVATE lfs_core)
endif()

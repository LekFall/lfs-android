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
    pkg_check_modules(UNICORN REQUIRED unicorn)
    pkg_check_modules(EGL REQUIRED egl)
    pkg_check_modules(GLES REQUIRED glesv2)

    target_include_directories(lfs_core PUBLIC ${UNICORN_INCLUDE_DIRS} ${EGL_INCLUDE_DIRS} ${GLES_INCLUDE_DIRS})
    target_link_libraries(lfs_core PUBLIC ${UNICORN_LIBRARIES} ${EGL_LIBRARIES} ${GLES_LIBRARIES} pthread dl m)

    add_executable(test_core tests/test_core.cpp)
    target_link_libraries(test_core PRIVATE lfs_core)

    add_executable(test_boot tests/test_boot.cpp)
    target_link_libraries(test_boot PRIVATE lfs_core)
endif()

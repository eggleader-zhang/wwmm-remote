cmake_minimum_required(VERSION 3.24)
# Android NDK 原生加密与媒体核心：薄 JNI 包装层，底层统一复用仓库根 mobile_core/。
project(wwmm_android_core LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# 静态库需要 PIC 才能链接进 libwwmm_android_core.so。
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# 定位仓库根目录：android/app/src/main/cpp 向上 5 层即仓库根。
get_filename_component(WWMM_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../../.." ABSOLUTE)
message(STATUS "WWMM Android: 仓库根目录 ${WWMM_REPO_ROOT}")

# 引入跨端共享的纯 C/C++ 核心（与 iOS WwmmCore.xcframework 共享同一份源码与三方库版本）。
set(WWMM_MOBILE_CORE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory("${WWMM_REPO_ROOT}/mobile_core" "${CMAKE_CURRENT_BINARY_DIR}/mobile_core" EXCLUDE_FROM_ALL)

add_library(wwmm_android_core SHARED wwmm_core.cpp)
target_compile_features(wwmm_android_core PRIVATE cxx_std_20)
target_compile_options(wwmm_android_core PRIVATE -Wall -Wextra -Wno-unused-parameter)

find_library(WWMM_ANDROID_LOG_LIBRARY log)
if(NOT WWMM_ANDROID_LOG_LIBRARY)
    message(FATAL_ERROR "未找到 Android NDK log 库")
endif()

target_link_libraries(wwmm_android_core PRIVATE
    wwmm_mobile_core
    ${WWMM_ANDROID_LOG_LIBRARY}
    m)

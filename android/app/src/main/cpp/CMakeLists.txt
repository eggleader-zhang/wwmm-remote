cmake_minimum_required(VERSION 3.24)
# Android NDK 原生加密与媒体核心：BoringSSL + libsrtp2 + libopus。
project(wwmm_android_core LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# 静态库需要 PIC 才能链接进 libwwmm_android_core.so。
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

include(FetchContent)

# 定位仓库根目录：android/app/src/main/cpp 向上 5 层即仓库根，
# 优先复用桌面端已下载的 build/_deps 缓存，缺失时再按桌面端 URL+SHA256 下载。
get_filename_component(WWMM_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../../.." ABSOLUTE)
set(WWMM_LOCAL_DEPS_DIR "${WWMM_REPO_ROOT}/build/_deps")
message(STATUS "WWMM Android: 仓库根目录 ${WWMM_REPO_ROOT}")
message(STATUS "WWMM Android: 本地依赖缓存 ${WWMM_LOCAL_DEPS_DIR}")

# 本地缓存命中时通过 FetchContent 的 SOURCE_DIR 覆盖变量直接复用源码，避免重复下载。
if(EXISTS "${WWMM_LOCAL_DEPS_DIR}/boringssl-src/CMakeLists.txt")
    set(FETCHCONTENT_SOURCE_DIR_BORINGSSL "${WWMM_LOCAL_DEPS_DIR}/boringssl-src" CACHE PATH "" FORCE)
    message(STATUS "WWMM Android: 复用本地 BoringSSL 源码")
endif()
if(EXISTS "${WWMM_LOCAL_DEPS_DIR}/media_srtp-src/CMakeLists.txt")
    set(FETCHCONTENT_SOURCE_DIR_MEDIA_SRTP "${WWMM_LOCAL_DEPS_DIR}/media_srtp-src" CACHE PATH "" FORCE)
    message(STATUS "WWMM Android: 复用本地 libsrtp 源码")
endif()
if(EXISTS "${WWMM_LOCAL_DEPS_DIR}/media_opus-src/CMakeLists.txt")
    set(FETCHCONTENT_SOURCE_DIR_MEDIA_OPUS "${WWMM_LOCAL_DEPS_DIR}/media_opus-src" CACHE PATH "" FORCE)
    message(STATUS "WWMM Android: 复用本地 libopus 源码")
endif()

# 以下 URL 与 SHA256 严格对齐桌面端 cmake/PairCrypto.cmake 与 cmake/DesktopMedia.cmake。
FetchContent_Declare(boringssl
    URL https://codeload.github.com/google/boringssl/tar.gz/5e7f7792f2223216967aa9abc6be8e5b1727e41d
    URL_HASH SHA256=5991b09e2a23e5cc18eb7cc4373448f4124727000aaa3cc2c62c0e09aad9d0f1
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR wwmm-populate-only)
FetchContent_Declare(media_srtp
    URL https://codeload.github.com/cisco/libsrtp/tar.gz/refs/tags/v2.8.1
    URL_HASH SHA256=ef5569220749529d778013aae1178391d972570a2b4f7288dda22effa875b07c
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR wwmm-populate-only)
FetchContent_Declare(media_opus
    URL https://downloads.xiph.org/releases/opus/opus-1.6.1.tar.gz
    URL_HASH SHA256=6ffcb593207be92584df15b32466ed64bbec99109f007c82205f0194572411a1
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR wwmm-populate-only)

FetchContent_MakeAvailable(boringssl media_srtp media_opus)

# 关闭三方库测试、示例与安装目标，避免给 Android 构建引入无关依赖。
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT FALSE)

# BoringSSL：使用 Android NDK clang 直接编译 arm64 汇编；若需排查汇编兼容问题可临时改为 ON。
# set(OPENSSL_NO_ASM ON CACHE BOOL "" FORCE)
add_subdirectory("${boringssl_SOURCE_DIR}" "${boringssl_BINARY_DIR}" EXCLUDE_FROM_ALL)

# libsrtp：关闭测试程序与外部 OpenSSL 引擎（使用内置 AES/HMAC 实现）。
set(LIBSRTP_TEST_APPS OFF CACHE BOOL "" FORCE)
set(ENABLE_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
set(ENABLE_OPENSSL OFF CACHE BOOL "" FORCE)
set(ENABLE_MBEDTLS OFF CACHE BOOL "" FORCE)
set(ENABLE_NSS OFF CACHE BOOL "" FORCE)
add_subdirectory("${media_srtp_SOURCE_DIR}" "${media_srtp_BINARY_DIR}" EXCLUDE_FROM_ALL)

# libopus：关闭测试/示例/共享库与安装配置生成。
set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_SHARED_LIBRARY OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(CMAKE_AUTOMOC OFF CACHE BOOL "" FORCE)
set(CMAKE_AUTOUIC OFF CACHE BOOL "" FORCE)
add_subdirectory("${media_opus_SOURCE_DIR}" "${media_opus_BINARY_DIR}" EXCLUDE_FROM_ALL)

# 统一确保静态库可重定位链接进 JNI 共享库。
set_target_properties(ssl crypto srtp2 opus PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(wwmm_android_core SHARED wwmm_core.cpp)
target_compile_features(wwmm_android_core PRIVATE cxx_std_20)
target_compile_options(wwmm_android_core PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_include_directories(wwmm_android_core PRIVATE
    "${boringssl_SOURCE_DIR}/include"
    "${media_srtp_SOURCE_DIR}/include"
    "${media_opus_SOURCE_DIR}/include")

find_library(WWMM_ANDROID_LOG_LIBRARY log)
if(NOT WWMM_ANDROID_LOG_LIBRARY)
    message(FATAL_ERROR "未找到 Android NDK log 库")
endif()

target_link_libraries(wwmm_android_core PRIVATE
    ssl
    crypto
    srtp2
    opus
    ${WWMM_ANDROID_LOG_LIBRARY}
    m)

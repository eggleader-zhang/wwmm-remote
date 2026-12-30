cmake_minimum_required(VERSION 3.24)
# WWMM Remote 跨端移动加密与媒体核心（Android JNI 与 iOS XCFramework 共用）：
# BoringSSL + libsrtp2 + libopus + Ed25519 + PBKDF2-SHA256。
project(wwmm_mobile_core LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# 静态库需要 PIC，便于链接进 Android JNI .so 或合并为 iOS 静态库。
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

option(WWMM_MOBILE_CORE_BUILD_TESTS "构建宿主机 mobile_core 单元测试" OFF)

include(FetchContent)

# 定位仓库根目录：优先复用桌面端已下载的 build/_deps 缓存，缺失时按相同 URL+SHA256 下载。
get_filename_component(WWMM_MOBILE_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(WWMM_LOCAL_DEPS_DIR "${WWMM_MOBILE_REPO_ROOT}/build/_deps")

if(EXISTS "${WWMM_LOCAL_DEPS_DIR}/boringssl-src/CMakeLists.txt")
    set(FETCHCONTENT_SOURCE_DIR_BORINGSSL "${WWMM_LOCAL_DEPS_DIR}/boringssl-src" CACHE PATH "" FORCE)
    message(STATUS "WWMM mobile_core: 复用本地 BoringSSL 源码")
endif()
if(EXISTS "${WWMM_LOCAL_DEPS_DIR}/media_srtp-src/CMakeLists.txt")
    set(FETCHCONTENT_SOURCE_DIR_MEDIA_SRTP "${WWMM_LOCAL_DEPS_DIR}/media_srtp-src" CACHE PATH "" FORCE)
    message(STATUS "WWMM mobile_core: 复用本地 libsrtp 源码")
endif()
if(EXISTS "${WWMM_LOCAL_DEPS_DIR}/media_opus-src/CMakeLists.txt")
    set(FETCHCONTENT_SOURCE_DIR_MEDIA_OPUS "${WWMM_LOCAL_DEPS_DIR}/media_opus-src" CACHE PATH "" FORCE)
    message(STATUS "WWMM mobile_core: 复用本地 libopus 源码")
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

# 关闭三方库测试、示例与共享库，避免引入无关构建目标。
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT FALSE)

if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
    # iOS 平台默认将可执行目标标记为 MACOSX_BUNDLE，关闭以避免 BoringSSL 的 bssl 安装规则报错。
    set(CMAKE_MACOSX_BUNDLE OFF)
    # iOS arm64 全系原生支持 NEON，关闭运行时探测并直接启用 NEON 内联优化。
    set(OPUS_MAY_HAVE_NEON OFF CACHE BOOL "" FORCE)
    set(OPUS_PRESUME_NEON ON CACHE BOOL "" FORCE)
endif()

# BoringSSL：作为静态库子工程编译。
add_subdirectory("${boringssl_SOURCE_DIR}" "${boringssl_BINARY_DIR}" EXCLUDE_FROM_ALL)

# libsrtp：关闭测试程序与外部加密引擎（使用内置 AES/HMAC 实现）。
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

if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
    # Opus 1.6.1 在关闭 RTCD (OPUS_MAY_HAVE_NEON=OFF) 但启用 OPUS_PRESUME_NEON 时，
    # celt/arm/pitch_arm.h 仍需 OPUS_ARM_MAY_HAVE_NEON_INTR 才暴露 celt_inner_prod_neon 声明。
    target_compile_definitions(opus PRIVATE OPUS_ARM_MAY_HAVE_NEON_INTR)
endif()

set_target_properties(ssl crypto srtp2 opus PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(wwmm_mobile_core STATIC src/wwmm_mobile_core.cpp)
target_compile_features(wwmm_mobile_core PRIVATE cxx_std_20)
target_compile_options(wwmm_mobile_core PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_include_directories(wwmm_mobile_core
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE
        "${boringssl_SOURCE_DIR}/include"
        "${media_srtp_SOURCE_DIR}/include"
        "${media_opus_SOURCE_DIR}/include")
target_link_libraries(wwmm_mobile_core
    PUBLIC
        ssl
        crypto
        srtp2
        opus)

if(WWMM_MOBILE_CORE_BUILD_TESTS)
    enable_testing()
    add_executable(wwmm_mobile_core_test tests/mobile_core_test.cpp)
    target_compile_features(wwmm_mobile_core_test PRIVATE cxx_std_20)
    target_compile_options(wwmm_mobile_core_test PRIVATE -Wall -Wextra)
    target_link_libraries(wwmm_mobile_core_test PRIVATE wwmm_mobile_core m)
    add_test(NAME wwmm_mobile_core_test COMMAND wwmm_mobile_core_test)
endif()

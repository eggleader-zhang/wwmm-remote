cmake_minimum_required(VERSION 3.24)
if(CMAKE_HOST_APPLE AND NOT CMAKE_TOOLCHAIN_FILE AND "$ENV{MACOSX_DEPLOYMENT_TARGET}" STREQUAL "")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "14.4" CACHE STRING "Minimum macOS deployment target")
endif()
project(WWMMRemote VERSION 3.4.8 LANGUAGES C CXX)
set(WWMM_BUILD_NUMBER 0 CACHE STRING "Native package build number")
configure_file(src/release_version.h.in release_version.h @ONLY)
set(wwmm_bundle_build "${PROJECT_VERSION}")
if(WWMM_BUILD_NUMBER GREATER 0)
    set(wwmm_bundle_build "${WWMM_BUILD_NUMBER}")
endif()
include(GNUInstallDirs)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
find_package(Qt6 6.8 REQUIRED COMPONENTS Widgets Network Concurrent)
qt_standard_project_setup()
if(MSVC)
    add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:/utf-8>")
endif()
include(CTest)
include(cmake/PairCrypto.cmake)
wwmm_add_pair_crypto()
include(cmake/DesktopMedia.cmake)
wwmm_add_desktop_media()

add_library(wwmm_lan STATIC
    src/lan_address.cpp src/lan_address.h
    src/lan_probe.cpp src/lan_probe.h
    src/device_store.cpp src/device_store.h
    src/discovery.cpp src/discovery.h
    src/pair_session.cpp src/pair_session.h
    src/pairing.cpp src/pairing.h
    src/trusted_channel.cpp src/trusted_channel.h
    src/cursor_shape.cpp src/cursor_shape.h
    src/desktop_session.cpp src/desktop_session.h src/desktop_display.h src/video_viewport.h
    src/session_data.cpp src/session_data.h src/session_displays.cpp
    src/session_transport.cpp src/session_transport.h
    src/internet_access.cpp src/internet_access.h
    src/desktop_input.cpp src/desktop_input.h src/input_keys.cpp
    src/video_packets.cpp src/video_packets.h
    src/video_link.cpp src/video_link.h src/session_media.cpp src/audio_stream.cpp src/audio_stream.h
    src/probe_message.cpp src/probe_message.h)
target_include_directories(wwmm_lan PUBLIC src)
target_link_libraries(wwmm_lan PUBLIC Qt6::Network ssl PRIVATE Qt6::Concurrent wwmm_webrtc srtp2 opus)
if(WIN32)
    target_sources(wwmm_lan PRIVATE platform/windows/vault.cpp platform/windows/discovery.cpp)
    target_link_libraries(wwmm_lan PRIVATE ws2_32 crypt32 dnsapi bcrypt)
elseif(APPLE)
    target_sources(wwmm_lan PRIVATE platform/macos/vault.cpp platform/macos/discovery.cpp)
    target_link_libraries(wwmm_lan PRIVATE "-framework Security" "-framework CoreFoundation")
endif()

add_library(wwmm_widgets STATIC src/main_window.cpp src/main_window.h src/devices_panel.cpp src/devices_panel.h
    src/auto_start.cpp src/auto_start.h src/windows_portable.h
    src/dialog_kit.cpp src/dialog_kit.h src/internet_dialogs.cpp src/internet_dialogs.h src/wwmm_theme.h
    src/settings_dialog.cpp src/settings_dialog.h
    src/desktop_tray.cpp src/desktop_tray.h
    src/desktop_update.cpp src/desktop_update.h
    src/virtual_display.cpp src/virtual_display.h
    src/desktop_controls.cpp src/desktop_controls.h src/desktop_viewer.cpp src/desktop_viewer.h
    src/input_window.cpp src/input_window.h src/transfer_bar.cpp src/transfer_bar.h src/clipboard_images.cpp src/clipboard_images.h)
target_link_libraries(wwmm_widgets PUBLIC wwmm_lan Qt6::Widgets)
target_include_directories(wwmm_widgets PUBLIC "${CMAKE_CURRENT_BINARY_DIR}")
if(APPLE)
    enable_language(OBJCXX)
    set(CMAKE_OBJCXX_STANDARD 20)
    add_library(wwmm_native STATIC platform/macos/video_encoder.mm platform/macos/video_decoder.mm
        platform/macos/capture.mm platform/macos/player.mm platform/macos/input.mm platform/macos/audio.mm
        platform/macos/dock_policy.mm platform/macos/virtual_display.mm)
    set_target_properties(wwmm_native PROPERTIES OBJCXX_STANDARD 20)
    target_compile_options(wwmm_native PRIVATE -fobjc-arc)
    target_link_libraries(wwmm_native PUBLIC wwmm_lan PRIVATE Qt6::Gui "-framework ScreenCaptureKit" "-framework VideoToolbox"
        "-framework CoreMedia" "-framework CoreVideo" "-framework CoreGraphics" "-framework Metal" "-framework QuartzCore" "-framework AppKit"
        "-framework ApplicationServices" "-framework Carbon" "-framework AudioToolbox" "-framework ColorSync" "-framework IOKit")
elseif(WIN32)
    target_sources(wwmm_widgets PRIVATE platform/windows/keyboard_grab.cpp platform/windows/console_bridge.cpp
        platform/windows/wheel_source.cpp platform/windows/wheel_source.h)
    target_link_libraries(wwmm_widgets PRIVATE user32 advapi32)
    add_library(wwmm_native STATIC platform/windows/desktop.cpp platform/windows/graphics_capture.cpp
        platform/windows/console_session.cpp platform/windows/headless_workspace.cpp platform/windows/display_target.cpp platform/windows/pointer.cpp platform/windows/input.cpp platform/windows/audio.cpp platform/windows/virtual_display.cpp)
    target_compile_definitions(wwmm_native PRIVATE NOMINMAX)
    target_link_libraries(wwmm_native PUBLIC wwmm_lan PRIVATE Qt6::Gui d3d11 d3dcompiler dxgi dxguid gdi32 mfplat mf mfuuid ole32 oleaut32 runtimeobject shcore strmiids user32 wmcodecdspuuid setupapi powrprof shell32 advapi32 winmm wtsapi32)
    if(MSVC)
        target_link_libraries(wwmm_native PRIVATE windowsapp)
    endif()
endif()
target_link_libraries(wwmm_widgets PRIVATE wwmm_native Qt6::Concurrent Qt6::Network)

qt_add_executable(wwmm_remote src/main.cpp)
qt_add_resources(wwmm_widgets "app_icons" PREFIX "/icons" BASE platform/icons
    FILES platform/icons/wwmm.png platform/icons/menubar.png platform/icons/menubar@2x.png)
if(WIN32)
    enable_language(RC)
    add_executable(wwmm_session_host platform/windows/console_service.cpp platform/windows/console_worker.cpp src/virtual_display.cpp)
    set_target_properties(wwmm_session_host PROPERTIES OUTPUT_NAME "wwmm-session-host")
    target_compile_definitions(wwmm_session_host PRIVATE UNICODE _UNICODE NOMINMAX)
    target_link_libraries(wwmm_session_host PRIVATE wwmm_native Qt6::Gui advapi32 user32 wtsapi32)
    if(MINGW)
        target_link_options(wwmm_session_host PRIVATE -municode)
    endif()
    install(TARGETS wwmm_session_host RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
    add_executable(wwmm_vdd_setup platform/windows/vdd_setup.cpp)
    set_target_properties(wwmm_vdd_setup PROPERTIES OUTPUT_NAME "wwmm-vdd-setup" AUTOMOC OFF AUTOUIC OFF)
    target_compile_definitions(wwmm_vdd_setup PRIVATE UNICODE _UNICODE NOMINMAX)
    target_link_libraries(wwmm_vdd_setup PRIVATE setupapi newdev cfgmgr32 crypt32 wintrust advapi32 ole32)
    set(vdd_setup_manifest "${CMAKE_CURRENT_SOURCE_DIR}/platform/windows/vdd_setup.manifest")
    if(MSVC)
        target_sources(wwmm_vdd_setup PRIVATE "${vdd_setup_manifest}")
        target_link_options(wwmm_vdd_setup PRIVATE /MANIFESTUAC:NO)
        set_property(TARGET wwmm_vdd_setup PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    else()
        file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/wwmm-vdd-setup.rc" CONTENT "1 24 \"${vdd_setup_manifest}\"\n")
        target_sources(wwmm_vdd_setup PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/wwmm-vdd-setup.rc")
        set_property(SOURCE "${CMAKE_CURRENT_BINARY_DIR}/wwmm-vdd-setup.rc" APPEND PROPERTY
            OBJECT_DEPENDS "${vdd_setup_manifest}")
        target_link_options(wwmm_vdd_setup PRIVATE -municode)
    endif()
    install(TARGETS wwmm_vdd_setup RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
    configure_file(platform/windows/version.rc.in "${CMAKE_CURRENT_BINARY_DIR}/wwmm-version.rc" @ONLY)
    target_sources(wwmm_remote PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/wwmm-version.rc")
    target_link_libraries(wwmm_remote PRIVATE shell32)
    set_property(SOURCE "${CMAKE_CURRENT_BINARY_DIR}/wwmm-version.rc" APPEND PROPERTY
        OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/platform/icons/WWMM.ico")
elseif(APPLE)
    set_source_files_properties(platform/icons/WWMM.icns PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    target_sources(wwmm_remote PRIVATE platform/icons/WWMM.icns)
endif()
set_target_properties(wwmm_remote PROPERTIES
    OUTPUT_NAME "WWMM Remote"
    WIN32_EXECUTABLE TRUE
    MACOSX_BUNDLE TRUE
    MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/platform/macos/Info.plist.in"
    MACOSX_BUNDLE_GUI_IDENTIFIER "dev.wwmm.remote"
    MACOSX_BUNDLE_BUNDLE_VERSION "${wwmm_bundle_build}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}")
target_link_libraries(wwmm_remote PRIVATE wwmm_widgets)
# Windows 的图形子系统可能不转发 Qt Test 标准输出。同时保存原始结果，供 CI 失败时读取。
function(wwmm_qt_test name target)
    add_test(NAME ${name} COMMAND ${target} ${ARGN} -o -,txt -o "${name}.qt-test.txt,txt")
    set_tests_properties(${name} PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_LOGGING_TO_CONSOLE=1" TIMEOUT 180)
endfunction()
include(cmake/Internet.cmake)

if(BUILD_TESTING)
    find_package(Qt6 REQUIRED COMPONENTS Test)
    if(APPLE)
        qt_add_executable(wwmm_video_bench research/desktop-video-bench.mm)
        target_compile_options(wwmm_video_bench PRIVATE -fobjc-arc)
        target_link_libraries(wwmm_video_bench PRIVATE wwmm_native wwmm_widgets "-framework AppKit" "-framework CoreVideo")
    endif()
    qt_add_executable(wwmm_tests tests/lan_test.cpp)
    target_link_libraries(wwmm_tests PRIVATE wwmm_widgets Qt6::Test)
    wwmm_qt_test(wwmm_lan_and_ui wwmm_tests)
    qt_add_executable(wwmm_pair_tests tests/pairing_test.cpp)
    target_link_libraries(wwmm_pair_tests PRIVATE wwmm_widgets Qt6::Test)
    wwmm_qt_test(wwmm_pairing_and_discovery wwmm_pair_tests)
    qt_add_executable(wwmm_desktop_tests tests/desktop_test.cpp)
    if(NOT WIN32)
        target_sources(wwmm_desktop_tests PRIVATE platform/windows/console_bridge.cpp platform/windows/console_session.cpp)
    endif()
    target_link_libraries(wwmm_desktop_tests PRIVATE wwmm_widgets Qt6::Test)
    wwmm_qt_test(wwmm_readonly_desktop wwmm_desktop_tests)
    # 完整测试集在本地运行，发行构建单独执行关键路径冒烟和公网集成测试。
    wwmm_qt_test(wwmm_ci_smoke wwmm_desktop_tests
             noTrustNoScreen controlConsentAndDelivery windowsMonitorHotplug macDisplayPlan
             windowsWheelDirection windowsWheelFallback)
    set_tests_properties(wwmm_ci_smoke PROPERTIES TIMEOUT 30)
endif()

install(TARGETS wwmm_remote BUNDLE DESTINATION . RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
if(APPLE)
    set(wwmm_notices "WWMM Remote.app/Contents/Resources/third-party")
else()
    set(wwmm_notices "${CMAKE_INSTALL_BINDIR}/third-party")
endif()
install(FILES "${WWMM_CRYPTO_LICENSE}" DESTINATION "${wwmm_notices}" RENAME BoringSSL-LICENSE)
install(FILES "${WWMM_WEBRTC_SOURCE}/LICENSE" DESTINATION "${wwmm_notices}" RENAME WebRTC-LICENSE)
install(FILES "${WWMM_WEBRTC_SOURCE}/PATENTS" DESTINATION "${wwmm_notices}" RENAME WebRTC-PATENTS)
install(FILES "${WWMM_ABSL_SOURCE}/LICENSE" DESTINATION "${wwmm_notices}" RENAME Abseil-LICENSE)
install(FILES "${WWMM_OPUS_SOURCE}/COPYING" DESTINATION "${wwmm_notices}" RENAME Opus-LICENSE)
install(FILES "${WWMM_SRTP_SOURCE}/LICENSE" DESTINATION "${wwmm_notices}" RENAME libSRTP-LICENSE)
get_filename_component(wwmm_qt_root "${Qt6_DIR}/../../.." ABSOLUTE)
install(FILES "${wwmm_qt_root}/sbom/qtbase-${Qt6_VERSION}.spdx" DESTINATION "${wwmm_notices}" OPTIONAL)
qt_generate_deploy_app_script(TARGET wwmm_remote OUTPUT_SCRIPT wwmm_deploy
    NO_UNSUPPORTED_PLATFORM_ERROR)
install(SCRIPT ${wwmm_deploy})

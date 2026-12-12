# 公网辅助进程与 Qt 通过匿名管道通信，不把另一套 TLS/ICE 依赖链接到桌面进程。
find_program(WWMM_GO go REQUIRED)
file(GLOB_RECURSE wwmm_network_sources CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/network/*.go")
set(wwmm_network_binary "${CMAKE_CURRENT_BINARY_DIR}/wwmm-network${CMAKE_EXECUTABLE_SUFFIX}")
set(wwmm_network_ldflags "-s -w")
if(WIN32)
    string(APPEND wwmm_network_ldflags " -H=windowsgui")
endif()
add_custom_command(OUTPUT "${wwmm_network_binary}"
    COMMAND "${CMAKE_COMMAND}" -E env CGO_ENABLED=0 "${WWMM_GO}" build -mod=readonly -trimpath
        "-ldflags=${wwmm_network_ldflags}" -o "${wwmm_network_binary}" ./cmd/wwmm-network
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/network"
    DEPENDS ${wwmm_network_sources} network/go.mod network/go.sum
    VERBATIM)
add_custom_target(wwmm_network DEPENDS "${wwmm_network_binary}")
add_dependencies(wwmm_remote wwmm_network)
if(APPLE)
    add_custom_target(wwmm_network_bundle
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/WWMM Remote.app/Contents/Helpers"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${wwmm_network_binary}"
            "${CMAKE_CURRENT_BINARY_DIR}/WWMM Remote.app/Contents/Helpers/"
        DEPENDS "${wwmm_network_binary}" VERBATIM)
    add_dependencies(wwmm_network_bundle wwmm_network)
    add_dependencies(wwmm_remote wwmm_network_bundle)
else()
    install(PROGRAMS "${wwmm_network_binary}" DESTINATION "${CMAKE_INSTALL_BINDIR}")
endif()

if(BUILD_TESTING)
    find_package(Qt6 REQUIRED COMPONENTS Test)
    set(wwmm_network_fixture "${CMAKE_CURRENT_BINARY_DIR}/wwmm-network-test${CMAKE_EXECUTABLE_SUFFIX}")
    add_custom_command(OUTPUT "${wwmm_network_fixture}"
        COMMAND "${WWMM_GO}" test -mod=readonly -c -o "${wwmm_network_fixture}" ./internal/agent
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/network"
        DEPENDS ${wwmm_network_sources} network/go.mod network/go.sum VERBATIM)
    add_custom_target(wwmm_network_test_helper DEPENDS "${wwmm_network_fixture}")
    qt_add_executable(wwmm_internet_tests tests/internet_test.cpp)
    target_link_libraries(wwmm_internet_tests PRIVATE wwmm_widgets Qt6::Test)
    add_dependencies(wwmm_internet_tests wwmm_network_test_helper)
    add_test(NAME wwmm_internet COMMAND wwmm_internet_tests)
    set_tests_properties(wwmm_internet PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 120)
endif()

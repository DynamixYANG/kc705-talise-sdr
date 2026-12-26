cmake_minimum_required(VERSION 3.16)
project(kc705-adrv9008-sdr VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 99)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
add_compile_options(-Wall -Wextra)

option(KC705_BUILD_SOAPY "Build the SoapySDR module" ON)
option(KC705_BUILD_TESTS "Build unit tests" ON)
option(KC705_BUILD_GUI "Build the legacy Qt configuration GUI (kc705-gui)" ON)
option(KC705_BUILD_TALISE_CONFIG "Build the Talise Config Tool (talise-config) and its backend" ON)

# Generated headers must match the YAML sources.
find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
    add_custom_target(regmap_check ALL
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/regmap/gen_regmap.py --check ${CMAKE_SOURCE_DIR}
        COMMENT "Checking generated register map headers")
endif()

# Firmware RPC core + simulated radio, compiled for the host (used by the device model)
add_library(kc705_cfgd_sim STATIC
    firmware/kc705-cfgd/src/rpc_server.c
    firmware/kc705-cfgd/src/use_case.c
    firmware/kc705-cfgd/src/radio_sim.c)
target_include_directories(kc705_cfgd_sim PUBLIC common/include firmware/kc705-cfgd/src)

find_package(Threads REQUIRED)

add_library(kc705 STATIC
    host/libkc705/src/Transport.cpp
    host/libkc705/src/Convert.cpp
    host/libkc705/src/Stream.cpp
    host/libkc705/src/RpcClient.cpp
    host/libkc705/src/Device.cpp
    host/libkc705/src/Burst.cpp
    host/libkc705/src/UdpTransport.cpp
    host/libkc705/src/PcieTransport.cpp
    host/libkc705/src/Link.cpp
    host/sim/DeviceModel.cpp
    host/sim/MockTransport.cpp)
target_include_directories(kc705 PUBLIC host/libkc705/include common/include PRIVATE host/sim)
target_link_libraries(kc705 PUBLIC kc705_cfgd_sim Threads::Threads)

add_executable(kc705-sim host/sim/kc705_sim_main.cpp)
target_include_directories(kc705-sim PRIVATE host/sim)
target_link_libraries(kc705-sim kc705)
install(TARGETS kc705-sim RUNTIME DESTINATION bin)


# Talise Config Tool backend (Qt-free, unit tested) — host/talise-config/core
if(KC705_BUILD_TALISE_CONFIG)
    add_library(tcfg_core STATIC
        host/talise-config/core/Fru.cpp
        host/talise-config/core/WaveCheck.cpp
        host/talise-config/core/RateMath.cpp
        host/talise-config/core/Ownership.cpp
        host/talise-config/core/Ad9528Model.cpp
        host/talise-config/core/Ad9528Regs.cpp
        host/talise-config/core/Dsp.cpp
        host/talise-config/core/Contract.cpp
        host/talise-config/core/DeviceApi.cpp
        host/talise-config/core/Dbg.cpp)
    target_include_directories(tcfg_core PUBLIC host/talise-config/core)
    target_link_libraries(tcfg_core PUBLIC kc705)
    add_executable(tcfg-board-test host/talise-config/tools/board_test.cpp)
    target_link_libraries(tcfg-board-test tcfg_core)
    add_executable(tcfg-mgmt-check host/talise-config/tools/mgmt_check.cpp)
    target_link_libraries(tcfg-mgmt-check tcfg_core)
    add_executable(tcfg-dbg-check host/talise-config/tools/dbg_check.cpp)
    target_link_libraries(tcfg-dbg-check tcfg_core)
    add_executable(tcfg-capture-check host/talise-config/tools/capture_check.cpp)
    target_link_libraries(tcfg-capture-check kc705)
endif()

if(KC705_BUILD_GUI)
    find_package(QT NAMES Qt6 Qt5 COMPONENTS Widgets QUIET)
    if(QT_FOUND)
        find_package(Qt${QT_VERSION_MAJOR} COMPONENTS Widgets QUIET)
    endif()
    if(QT_FOUND AND Qt${QT_VERSION_MAJOR}Widgets_FOUND)
        set(CMAKE_AUTOMOC ON)
        add_executable(kc705-gui host/gui/main.cpp host/gui/MainWindow.cpp host/gui/DeviceWorker.cpp
                                 host/gui/SpectrumView.cpp)
        target_link_libraries(kc705-gui kc705 Qt${QT_VERSION_MAJOR}::Widgets)
        install(TARGETS kc705-gui RUNTIME DESTINATION bin)
        if(KC705_BUILD_TESTS)
            enable_testing()
            add_test(NAME kc705_gui_selftest
                     COMMAND kc705-gui transport=mock --shots ${CMAKE_BINARY_DIR}/gui_shots)
            set_tests_properties(kc705_gui_selftest PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
        endif()

        if(KC705_BUILD_TALISE_CONFIG)
            file(GLOB TCFG_PAGES host/talise-config/gui/pages/*.cpp)
            # Registers tab: regmap.yaml embedded at configure time (re-run cmake when it changes)
            file(READ ${CMAKE_SOURCE_DIR}/docs/regmap/regmap.yaml TCFG_REGMAP_YAML)
            configure_file(host/talise-config/gui/RegmapData.cpp.in ${CMAKE_BINARY_DIR}/tcfg_regmap.cpp @ONLY)
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/docs/regmap/regmap.yaml)
            add_executable(talise-config
                host/talise-config/gui/main.cpp host/talise-config/gui/MainWindow.cpp host/talise-config/gui/Session.cpp
                host/talise-config/gui/Page.cpp host/talise-config/gui/StatusBar.cpp host/talise-config/gui/Style.cpp
                host/talise-config/gui/Widgets.cpp host/talise-config/gui/FlowDiagram.cpp host/talise-config/gui/Plot.cpp
                ${TCFG_PAGES} ${CMAKE_BINARY_DIR}/tcfg_regmap.cpp)
            target_include_directories(talise-config PRIVATE host/talise-config/gui)
            target_link_libraries(talise-config tcfg_core Qt${QT_VERSION_MAJOR}::Widgets)
            install(TARGETS talise-config RUNTIME DESTINATION bin)
            if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
                set(TCFG_WATERFALL host/talise-config/tools/waterfall)
                add_executable(orx_drain ${TCFG_WATERFALL}/orx_drain.c)
                target_include_directories(orx_drain PRIVATE common/include)
                add_dependencies(talise-config orx_drain)
                configure_file(${TCFG_WATERFALL}/orx_waterfall.py orx_waterfall.py COPYONLY)
                install(TARGETS orx_drain RUNTIME DESTINATION bin)
                install(PROGRAMS ${TCFG_WATERFALL}/orx_waterfall.py DESTINATION bin)
            endif()
            if(KC705_BUILD_TESTS)
                enable_testing()
                add_test(NAME talise_config_selftest
                         COMMAND talise-config transport=mock --shots ${CMAKE_BINARY_DIR}/talise_shots)
                set_tests_properties(talise_config_selftest PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 300)
            endif()
        endif()
        set(CMAKE_AUTOMOC OFF)
    else()
        message(WARNING "Qt Widgets not found: skipping kc705-gui (apt install qt6-base-dev libgl1-mesa-dev)")
    endif()
endif()

if(KC705_BUILD_SOAPY)
    find_package(SoapySDR CONFIG)
    if(SoapySDR_FOUND)
        SOAPY_SDR_MODULE_UTIL(
            TARGET kc705Support
            SOURCES host/soapy/Registration.cpp host/soapy/KC705Device.cpp host/soapy/KC705Streaming.cpp
            LIBRARIES kc705)
    else()
        message(WARNING "SoapySDR not found: skipping the SoapySDR module (apt install libsoapysdr-dev)")
    endif()
endif()

if(KC705_BUILD_TESTS)
    find_package(GTest)
    if(GTest_FOUND)
        enable_testing()
        add_executable(kc705_tests
            host/tests/test_packet.cpp
            host/tests/test_convert.cpp
            host/tests/test_rpc.cpp
            host/tests/test_stream.cpp
            host/tests/test_burst.cpp
            host/tests/test_udp.cpp
            host/tests/test_pcie.cpp
            host/tests/test_link.cpp)
        target_include_directories(kc705_tests PRIVATE host/sim host/libkc705/src)
        target_link_libraries(kc705_tests kc705 GTest::gtest_main)
        target_compile_definitions(kc705_tests PRIVATE KC705_SIM_PATH="$<TARGET_FILE:kc705-sim>")
        add_dependencies(kc705_tests kc705-sim)
        include(GoogleTest)
        gtest_discover_tests(kc705_tests)
        if(KC705_BUILD_TALISE_CONFIG)
            add_executable(tcfg_tests host/tests/test_talise_config.cpp)
            target_link_libraries(tcfg_tests tcfg_core GTest::gtest_main)
            gtest_discover_tests(tcfg_tests)
        endif()
        if(SoapySDR_FOUND)
            add_executable(kc705_soapy_tests host/tests/test_soapy.cpp)
            target_link_libraries(kc705_soapy_tests SoapySDR GTest::gtest_main)
            target_compile_definitions(kc705_soapy_tests PRIVATE KC705_MODULE_PATH="$<TARGET_FILE:kc705Support>")
            add_dependencies(kc705_soapy_tests kc705Support)
            gtest_discover_tests(kc705_soapy_tests)
        endif()
    else()
        message(WARNING "GoogleTest not found: tests disabled (apt install libgtest-dev)")
    endif()
endif()

# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# =============================================================================
# ModemTerminalPortable - the part of the terminal that also builds for an
# embedded modem. Configure this directory by itself:
#
#     cmake -S portable -B build/portable
#
# It does not look for Qt or a thread library, and it does not apply the
# desktop host's required compiler version or module factory. Any C++23
# compiler will do. Exceptions and RTTI are off, as in firmware.
#
# It holds the station contract and ALE1 wire codec, and with
# MODEM_TERMINAL_PORTABLE_ENGINE=ON the
# station engine and its settings validator, which also need the installed
# modem core (-DCMAKE_PREFIX_PATH=<core install>): the engine calls the core's
# ALE protocol and modulation. The codec itself needs no core package. This
# builds framing/payload logic, not a USB driver or an embedded endpoint.
# =============================================================================
cmake_minimum_required(VERSION 3.25)
project(ModemTerminalPortable VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(MODEM_TERMINAL_PORTABLE_BUILD_TESTS "Build the host tests of the portable targets" ON)
option(MODEM_TERMINAL_PORTABLE_ENGINE "Build the station engine too; needs the installed modem core" OFF)
option(MODEM_TERMINAL_PORTABLE_ENGINE_TESTS "Link and run the engine tests (the core must be built by this compiler)" ON)

add_library(modem_portable_options INTERFACE)
if(MSVC)
    string(REGEX REPLACE "(^| )/EHsc( |$)" " " CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    string(REGEX REPLACE "(^| )/GR( |$)" " " CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    target_compile_options(modem_portable_options INTERFACE /W4 /WX /permissive- /GR-)
    target_compile_definitions(modem_portable_options INTERFACE _HAS_EXCEPTIONS=0)
else()
    target_compile_options(modem_portable_options INTERFACE
        -Wall -Wextra -Wpedantic -Wconversion -Werror -fno-exceptions -fno-rtti)
endif()

include("${CMAKE_CURRENT_LIST_DIR}/../shared/station/ale_contract.cmake")
set(MODEM_REMOTE_WIRE_OPTIONS_TARGET modem_portable_options)
include("${CMAKE_CURRENT_LIST_DIR}/../shared/remote_modem/remote_wire.cmake")
add_library(modem_remote_wire_check OBJECT remote_wire_check.cpp)
target_link_libraries(modem_remote_wire_check PRIVATE ModemTerminal::RemoteWire modem_portable_options)

# Compiles every portable header by itself under the options above, so a
# consumer that builds no tests still learns of a header that stopped being
# self-contained or portable.
add_library(modem_station_contract_check OBJECT station_contract_check.cpp)
target_link_libraries(modem_station_contract_check PRIVATE ModemTerminal::StationContract modem_portable_options)

if(MODEM_TERMINAL_PORTABLE_ENGINE)
    # The core's own targets carry its runtime requirements. This entry adds
    # its warning and no-exceptions options on top, to every engine source.
    find_package(ModemCore 0.3.0 CONFIG REQUIRED COMPONENTS Common M141)
    set(MODEM_STATION_OPTIONS_TARGET modem_portable_options)
    include("${CMAKE_CURRENT_LIST_DIR}/../shared/station/station_engine.cmake")

    # Each engine header compiled by itself, so none leans on a neighbour or
    # on a host type; and the whole engine, which links no Qt, thread library,
    # file API, device API, host session or module loader.
    add_library(modem_station_engine_check OBJECT station_engine_check.cpp)
    target_link_libraries(modem_station_engine_check PRIVATE ModemTerminal::StationEngine modem_portable_options)
endif()

if(MODEM_TERMINAL_PORTABLE_BUILD_TESTS)
    enable_testing()
    include("${CMAKE_CURRENT_LIST_DIR}/../tests/cmake/TerminalTesting.cmake")
    include("${CMAKE_CURRENT_LIST_DIR}/../tests/shared/station/AleContractTests.cmake")
    add_ale_contract_tests(modem_portable_options)
    include("${CMAKE_CURRENT_LIST_DIR}/../tests/shared/remote_modem/RemoteWireTests.cmake")
    add_remote_wire_tests(modem_portable_options)
    if(MODEM_TERMINAL_PORTABLE_ENGINE AND MODEM_TERMINAL_PORTABLE_ENGINE_TESTS)
        include("${CMAKE_CURRENT_LIST_DIR}/../tests/shared/station/StationEngineTests.cmake")
        add_station_engine_tests(modem_portable_options)
    endif()
endif()

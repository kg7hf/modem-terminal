# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# Reusable file and serial adapters used by the standalone providers and legacy host.
# Legacy host/audio composition is owned by legacy/platform/CMakeLists.txt.
add_library(modem_file_io STATIC file_io.cpp)
# This shared implementation is also linked into a loadable provider.
set_target_properties(modem_file_io PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(modem_file_io PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(modem_file_io PUBLIC modem_project_options Modem::Common)
add_library(ModemTerminal::FileIO ALIAS modem_file_io)
if(MSVC)
    # Keep the checked portable fopen and _wfopen behavior on the shared CRT.
    target_compile_definitions(modem_file_io PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

# The OS serial port needs only Modem::Common, so the standalone graph builds it
# too: the Icom Radio provider links it, and the legacy DTE/CDC composition
# reuses the same target.
add_library(modem_native_serial STATIC native_serial_port.cpp serial_port_discovery.cpp)
set_target_properties(modem_native_serial PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(modem_native_serial PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(modem_native_serial PUBLIC modem_project_options Modem::Common)
add_library(ModemTerminal::NativeSerial ALIAS modem_native_serial)

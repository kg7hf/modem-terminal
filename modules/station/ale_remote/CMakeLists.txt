# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# The PC provider for the embedded ALE modem. The conversation with the modem
# (modem_remote_client) is plain C++ over a byte transport and a clock, so it is
# tested with a stand-in modem; the serial port and the module shell are the
# Windows parts. The module is the station role loaded by the host on the
# coordinated module contract.
add_library(modem_remote_client STATIC remote_client.cpp)
set_target_properties(modem_remote_client PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(modem_remote_client PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(modem_remote_client PUBLIC ModemTerminal::RemoteWire PRIVATE modem_project_options)
add_library(ModemTerminal::RemoteClient ALIAS modem_remote_client)

if(WIN32)
    # The loadable module: the station role over a Windows COM port. Consumers load
    # the library through the versioned factory symbol; nothing links its objects.
    add_library(terminal_ale_remote_station_module MODULE
        remote_station_module.cpp
        serial_port_win.cpp)
    target_link_libraries(terminal_ale_remote_station_module PRIVATE terminal_module_contract ModemTerminal::RemoteClient)
    set_target_properties(terminal_ale_remote_station_module PROPERTIES
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN YES)
endif()

if(MODEM_TERMINAL_BUILD_TESTS)
    add_subdirectory("${PROJECT_SOURCE_DIR}/tests/modules/station/ale_remote" "${CMAKE_CURRENT_BINARY_DIR}/tests")
endif()

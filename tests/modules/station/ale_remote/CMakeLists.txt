# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# The PC provider's conversation with the embedded modem, driven against a
# stand-in modem and a manual clock. Portable: no COM port and no Windows.
add_executable(remote_client_tests remote_client_tests.cpp)
target_link_libraries(remote_client_tests PRIVATE ModemTerminal::RemoteClient modem_project_options Catch2::Catch2WithMain)
target_include_directories(remote_client_tests PRIVATE "${CMAKE_CURRENT_LIST_DIR}")
catch_discover_tests(remote_client_tests TEST_PREFIX "remote-serial: "
    DISCOVERY_MODE PRE_TEST
    ADD_TAGS_AS_LABELS)

if(TARGET terminal_ale_remote_station_module)
    # The module loaded through the registry, with no modem attached.
    add_executable(remote_module_tests remote_module_tests.cpp)
    target_link_libraries(remote_module_tests PRIVATE ModemTerminal::Framework terminal_module_contract Catch2::Catch2WithMain)
    add_dependencies(remote_module_tests terminal_ale_remote_station_module)
    # The hidden hardware case reads TERMINAL_REMOTE_PORT with the checked-in C calls, as other tests do.
    target_compile_definitions(remote_module_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_definitions(remote_module_tests PRIVATE
        TERMINAL_ALE_REMOTE_LIBRARY="$<TARGET_FILE:terminal_ale_remote_station_module>")
    catch_discover_tests(remote_module_tests TEST_PREFIX "remote-serial: "
        DISCOVERY_MODE PRE_TEST
        ADD_TAGS_AS_LABELS)
endif()

if(WIN32)
    # Real port implementation, with Win32 calls replaced: no physical COM port.
    add_executable(remote_serial_port_tests serial_port_win_tests.cpp
        "${PROJECT_SOURCE_DIR}/modules/station/ale_remote/serial_port_win.cpp")
    target_link_libraries(remote_serial_port_tests PRIVATE ModemTerminal::RemoteClient modem_project_options Catch2::Catch2WithMain)
    catch_discover_tests(remote_serial_port_tests TEST_PREFIX "remote-serial: "
        DISCOVERY_MODE PRE_TEST ADD_TAGS_AS_LABELS)
endif()

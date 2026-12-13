# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# ST11 provider tests: the lifecycle over an injected transport, so pre-send
# cancellation is deterministic; and the actual library, loaded through the
# registry for its role, against a loopback HTTP server that lives only in the
# test. Both run natively on Windows and Linux.
add_executable(terminal_network_tests http_client_module_tests.cpp "${PROJECT_SOURCE_DIR}/modules/network/http_client_module.cpp")
target_include_directories(terminal_network_tests PRIVATE ${PROJECT_SOURCE_DIR}/modules/network)
target_link_libraries(terminal_network_tests PRIVATE terminal_module_contract Threads::Threads Catch2::Catch2WithMain)
catch_discover_tests(terminal_network_tests TEST_PREFIX "standalone-st11: "
    DISCOVERY_MODE PRE_TEST
    ADD_TAGS_AS_LABELS)

add_executable(terminal_network_dll_tests network_dll_tests.cpp)
target_link_libraries(terminal_network_dll_tests PRIVATE ModemTerminal::Framework Threads::Threads Catch2::Catch2WithMain)
if(WIN32)
    target_link_libraries(terminal_network_dll_tests PRIVATE ws2_32)
endif()
add_dependencies(terminal_network_dll_tests terminal_network_module)
target_compile_definitions(terminal_network_dll_tests PRIVATE TERMINAL_NETWORK_MODULE="$<TARGET_FILE:terminal_network_module>")
if(MSVC)
    target_compile_definitions(terminal_network_dll_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
catch_discover_tests(terminal_network_dll_tests TEST_PREFIX "standalone-st11: "
    DISCOVERY_MODE PRE_TEST
    ADD_TAGS_AS_LABELS
    PROPERTIES TIMEOUT 60)

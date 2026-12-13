# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# ST09B provider tests: the lifecycle over a gated sink, so a stalled or failing
# disk is deterministic; and the actual library loaded through its factory.
add_executable(terminal_logging_tests logging_module_tests.cpp "${PROJECT_SOURCE_DIR}/modules/logging/logging_module.cpp")
target_include_directories(terminal_logging_tests PRIVATE ${PROJECT_SOURCE_DIR}/modules/logging)
target_link_libraries(terminal_logging_tests PRIVATE terminal_module_contract Modem::Common Threads::Threads Catch2::Catch2WithMain)
catch_discover_tests(terminal_logging_tests TEST_PREFIX "standalone-st09b: "
    DISCOVERY_MODE PRE_TEST
    ADD_TAGS_AS_LABELS)

add_executable(terminal_logging_dll_tests logging_dll_tests.cpp)
target_include_directories(terminal_logging_dll_tests PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(terminal_logging_dll_tests PRIVATE terminal_module_contract Modem::Common Catch2::Catch2WithMain ${CMAKE_DL_LIBS})
add_dependencies(terminal_logging_dll_tests terminal_logging_module)
target_compile_definitions(terminal_logging_dll_tests PRIVATE TERMINAL_LOGGING_MODULE="$<TARGET_FILE:terminal_logging_module>")
if(MSVC)
    target_compile_definitions(terminal_logging_dll_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
catch_discover_tests(terminal_logging_dll_tests TEST_PREFIX "standalone-st09b: "
    DISCOVERY_MODE PRE_TEST
    ADD_TAGS_AS_LABELS)

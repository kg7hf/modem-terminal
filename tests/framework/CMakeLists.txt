# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

find_package(Threads REQUIRED)

# This provider is synthetic. Its object code is never linked into the host test.
add_library(terminal_synthetic_module MODULE synthetic_module.cpp synthetic_station.cpp)
target_link_libraries(terminal_synthetic_module PRIVATE terminal_module_contract Threads::Threads)
set_target_properties(terminal_synthetic_module PROPERTIES
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES)

add_library(terminal_previous_factory MODULE previous_factory.cpp)
target_link_libraries(terminal_previous_factory PRIVATE terminal_module_contract)
set_target_properties(terminal_previous_factory PROPERTIES
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES)

add_executable(terminal_st01_tests module_tests.cpp session_tests.cpp plugin_supervisor_tests.cpp station_role_tests.cpp)
target_link_libraries(terminal_st01_tests PRIVATE ModemTerminal::Framework Catch2::Catch2WithMain)
add_dependencies(terminal_st01_tests terminal_synthetic_module terminal_previous_factory)
target_compile_definitions(terminal_st01_tests PRIVATE TERMINAL_PREVIOUS_FACTORY="$<TARGET_FILE:terminal_previous_factory>")
if(MSVC)
    # The lifecycle fixture reads scoped test options with checked getenv.
    target_compile_definitions(terminal_synthetic_module PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_definitions(terminal_st01_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

foreach(target terminal_st01_tests terminal_synthetic_module)
    set_target_properties(${target} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/ST01 package"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/ST01 package")
endforeach()

catch_discover_tests(terminal_st01_tests TEST_PREFIX "standalone-st01: "
    TEST_SPEC "~[.quarantine]"
    DISCOVERY_MODE PRE_TEST
    ADD_TAGS_AS_LABELS
    PROPERTIES ENVIRONMENT "TERMINAL_ST01_MODULE=$<TARGET_FILE:terminal_synthetic_module>")

# An abandoned provider intentionally persists until this test process exits.
add_test(NAME "standalone-st01: abandoned registry prevents replacement"
    COMMAND terminal_st01_tests "[.quarantine]")
set_tests_properties("standalone-st01: abandoned registry prevents replacement" PROPERTIES
    LABELS "standalone-terminal;standalone-st01"
    ENVIRONMENT "TERMINAL_ST01_MODULE=$<TARGET_FILE:terminal_synthetic_module>"
    TIMEOUT 30)

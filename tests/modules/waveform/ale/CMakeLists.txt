# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

add_executable(terminal_ale_provider_tests provider_tests.cpp amd_proof_tests.cpp)
# AleLink supplies the shared frame renderer: the live station cases stimulate
# the loaded provider with core-rendered audio instead of canned captures.
target_link_libraries(terminal_ale_provider_tests PRIVATE terminal_module_contract ModemTerminal::AleLink Catch2::Catch2WithMain)
add_dependencies(terminal_ale_provider_tests terminal_ale_module)
if(MSVC)
    # CTest supplies fixture paths through checked getenv.
    target_compile_definitions(terminal_ale_provider_tests PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
endif()

# One package directory holds the test driver and the actual loadable provider.
foreach(target terminal_ale_provider_tests terminal_ale_module)
    set_target_properties(${target} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/ST03 package"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/ST03 package")
endforeach()

# The independent ION2G input is a configure-time requirement; an absent or
# wrong input fails the required cases explicitly, it never skips them.
set(TERMINAL_ST03_ION2G_WAV "" CACHE FILEPATH "Independent retained ION2G WAV for the ST03 replay identity cases")
catch_discover_tests(terminal_ale_provider_tests TEST_PREFIX "standalone-st03: "
    DISCOVERY_MODE PRE_TEST
    ADD_TAGS_AS_LABELS
    PROPERTIES ENVIRONMENT "TERMINAL_ST03_ALE_MODULE=$<TARGET_FILE:terminal_ale_module>"
    ENVIRONMENT_MODIFICATION "TERMINAL_ST03_ION2G_WAV=set:${TERMINAL_ST03_ION2G_WAV}")

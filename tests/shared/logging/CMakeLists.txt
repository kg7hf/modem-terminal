# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

add_executable(logging_backend_tests host_diagnostics_tests.cpp)
target_link_libraries(logging_backend_tests PRIVATE ModemTerminal::LoggingBackend modem_project_options Catch2::Catch2WithMain)
if(MSVC)
    # These tests use checked portable C file calls, as the provider tests do.
    target_compile_definitions(logging_backend_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

catch_discover_tests(logging_backend_tests TEST_PREFIX "standalone-st09a: "
    DISCOVERY_MODE PRE_TEST
    ADD_TAGS_AS_LABELS)

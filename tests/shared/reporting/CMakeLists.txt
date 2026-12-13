# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

add_executable(hflink_report_tests hflink_report_tests.cpp)
target_link_libraries(hflink_report_tests PRIVATE ModemTerminal::Reporting modem_project_options Catch2::Catch2WithMain)

catch_discover_tests(hflink_report_tests TEST_PREFIX "standalone-st11: "
    DISCOVERY_MODE PRE_TEST
    ADD_TAGS_AS_LABELS)

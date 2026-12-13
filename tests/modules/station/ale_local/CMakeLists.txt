# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# The local ALE station module loaded through the module registry, with the
# host's Radio, Audio, receive route and settings store replaced by test
# objects. The module DLL is built by modules/station/ale_local.
add_executable(terminal_ale_local_station_tests local_station_tests.cpp)
target_link_libraries(terminal_ale_local_station_tests PRIVATE
    ModemTerminal::Framework ModemTerminal::StationEngine terminal_module_contract Catch2::Catch2WithMain)
add_dependencies(terminal_ale_local_station_tests terminal_ale_local_station_module)
target_compile_definitions(terminal_ale_local_station_tests PRIVATE
    TERMINAL_ALE_LOCAL_LIBRARY="$<TARGET_FILE:terminal_ale_local_station_module>")

catch_discover_tests(terminal_ale_local_station_tests TEST_PREFIX "remote-ale-local: "
    DISCOVERY_MODE PRE_TEST
    ADD_TAGS_AS_LABELS)

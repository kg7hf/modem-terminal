# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# The station engine and settings validator tests. The desktop graph and
# portable/ both build these sources, each with its own warning and runtime
# options. They use no Qt, thread, file or device.
function(add_station_engine_tests options_target)
    add_executable(station_engine_tests
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/settings_validator_tests.cpp"
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/station_engine_tests.cpp")
    target_link_libraries(station_engine_tests PRIVATE
        ModemTerminal::StationEngine ${options_target} Catch2::Catch2WithMain)
    catch_discover_tests(station_engine_tests TEST_PREFIX "remote-ale-p2: "
        DISCOVERY_MODE PRE_TEST
        ADD_TAGS_AS_LABELS)
endfunction()

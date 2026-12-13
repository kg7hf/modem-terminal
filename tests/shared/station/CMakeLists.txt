# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

add_executable(station_profile_store_tests
    station_profile_store_tests.cpp contact_directory_tests.cpp amd_presets_tests.cpp)
target_link_libraries(station_profile_store_tests PRIVATE ModemTerminal::StationStore ModemTerminal::FileIO modem_project_options Catch2::Catch2WithMain)
if(MSVC)
    # These tests use checked portable C file calls, as the provider tests do.
    target_compile_definitions(station_profile_store_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

catch_discover_tests(station_profile_store_tests TEST_PREFIX "standalone-st05a: "
    DISCOVERY_MODE PRE_TEST
    ADD_TAGS_AS_LABELS)

include(AleContractTests.cmake)
add_ale_contract_tests(modem_project_options)

include(StationEngineTests.cmake)
add_station_engine_tests(modem_project_options)

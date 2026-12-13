# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# The local ALE station module: the portable station engine behind the station
# role, loaded by the host on the coordinated module contract. It reaches the
# PC's Radio, Audio and receive route only through the services the host lends
# at creation (include/terminal/station_host.hpp) and is driven by the host's
# owner step. Nothing links its objects; consumers load the library through the
# versioned factory symbol.
add_library(terminal_ale_local_station_module MODULE
    local_station.cpp
    ale_local_provider.cpp)
target_link_libraries(terminal_ale_local_station_module PRIVATE terminal_module_contract ModemTerminal::StationEngine Modem::Common)
set_target_properties(terminal_ale_local_station_module PROPERTIES
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES)

if(MODEM_TERMINAL_BUILD_TESTS)
    add_subdirectory("${PROJECT_SOURCE_DIR}/tests/modules/station/ale_local" "${CMAKE_CURRENT_BINARY_DIR}/tests")
endif()

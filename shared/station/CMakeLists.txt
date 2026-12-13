# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# Portable station identity and operator-tool persistence.
add_library(modem_station_store STATIC station_profile_store.cpp contact_directory.cpp amd_presets.cpp)
set_target_properties(modem_station_store PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(modem_station_store PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(modem_station_store
    PUBLIC ModemTerminal::AleReceive
    PRIVATE ModemTerminal::FileIO Modem::Api modem_project_options)
add_library(ModemTerminal::StationStore ALIAS modem_station_store)

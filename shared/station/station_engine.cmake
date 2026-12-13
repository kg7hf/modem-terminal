# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# The portable ALE station engine and its settings validator. The engine
# rules, the validator and everything they link are free of Qt, a thread
# library, files, native devices, the host session and the module loader.
# This one definition serves the desktop graph and the standalone portable/
# entry, so neither can drift from the other.
#
# The includer provides the Modem::M141 and Modem::Common targets and may set
# MODEM_STATION_OPTIONS_TARGET to the warning and runtime options target that
# these sources are built with.
include("${CMAKE_CURRENT_LIST_DIR}/ale_contract.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/../ale/station_core.cmake")
if(NOT TARGET modem_station_engine)
    add_library(modem_station_engine STATIC
        "${CMAKE_CURRENT_LIST_DIR}/settings_validator.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/station_engine.cpp")
    target_include_directories(modem_station_engine PUBLIC "${CMAKE_CURRENT_LIST_DIR}/../..")
    target_link_libraries(modem_station_engine PUBLIC ModemTerminal::StationContract ModemTerminal::AleStationCore)
    if(MODEM_STATION_OPTIONS_TARGET)
        target_link_libraries(modem_station_engine PRIVATE ${MODEM_STATION_OPTIONS_TARGET})
    endif()
    add_library(ModemTerminal::StationEngine ALIAS modem_station_engine)
endif()

# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# The portable core of the ALE station: scan, link and playback. The transmit
# waveform they play is rendered by the installed modem core (M141's
# ale_tx_render). Standard library and that core only: no host session, thread
# library, file API or device API.
# This one definition serves the desktop graph and the standalone portable/
# entry, so neither can drift from the other.
#
# The includer provides the Modem::M141 and Modem::Common targets and may set
# MODEM_STATION_OPTIONS_TARGET to the warning and runtime options target that
# these sources are built with.
if(NOT TARGET modem_ale_station_core)
    add_library(modem_ale_station_core STATIC
        "${CMAKE_CURRENT_LIST_DIR}/scan_coordinator.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/link_controller.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/link_playback.cpp")
    target_include_directories(modem_ale_station_core PUBLIC "${CMAKE_CURRENT_LIST_DIR}/../..")
    target_link_libraries(modem_ale_station_core PUBLIC Modem::M141 Modem::Common)
    if(MODEM_STATION_OPTIONS_TARGET)
        target_link_libraries(modem_ale_station_core PRIVATE ${MODEM_STATION_OPTIONS_TARGET})
    endif()
    add_library(ModemTerminal::AleStationCore ALIAS modem_ale_station_core)
endif()

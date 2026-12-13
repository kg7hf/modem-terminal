# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# The portable ALE station contract: bounded values and result reservations.
# Header-only, standard library only. This one definition serves the desktop
# graph and the standalone portable/ entry, so neither can drift from the other.
if(NOT TARGET modem_station_contract)
    add_library(modem_station_contract INTERFACE)
    target_sources(modem_station_contract INTERFACE FILE_SET HEADERS
        BASE_DIRS "${CMAKE_CURRENT_LIST_DIR}/../.."
        FILES
            "${CMAKE_CURRENT_LIST_DIR}/ale_contract.hpp"
            "${CMAKE_CURRENT_LIST_DIR}/ale_result_reservations.hpp")
    target_compile_features(modem_station_contract INTERFACE cxx_std_23)
    add_library(ModemTerminal::StationContract ALIAS modem_station_contract)
endif()

# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# Reusable ALE1 codec target for desktop and firmware consumers.
# Includers may set MODEM_REMOTE_WIRE_OPTIONS_TARGET to their own warning/runtime
# options target before inclusion. No desktop root, Qt, device API or core package.
include("${CMAKE_CURRENT_LIST_DIR}/../station/ale_contract.cmake")
if(NOT TARGET modem_remote_wire)
    add_library(modem_remote_wire STATIC "${CMAKE_CURRENT_LIST_DIR}/ale1_wire.cpp")
    target_link_libraries(modem_remote_wire PUBLIC ModemTerminal::StationContract)
    if(MODEM_REMOTE_WIRE_OPTIONS_TARGET)
        target_link_libraries(modem_remote_wire PRIVATE ${MODEM_REMOTE_WIRE_OPTIONS_TARGET})
    endif()
    add_library(ModemTerminal::RemoteWire ALIAS modem_remote_wire)
endif()

# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# Desktop selects its own compiler/runtime options; the source definition is
# shared with portable/ and firmware consumers. No wire behavior changes here.
set(MODEM_REMOTE_WIRE_OPTIONS_TARGET modem_project_options)
include("${CMAKE_CURRENT_LIST_DIR}/remote_wire.cmake")
# Only the desktop graph requires this archive in a shared provider.
set_target_properties(modem_remote_wire PROPERTIES POSITION_INDEPENDENT_CODE ON)

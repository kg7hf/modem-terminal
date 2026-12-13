# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# Portable control-owner model (lifecycle + command path), core-only.
add_library(modem_host_session STATIC host_session.cpp)
# This shared implementation is also linked into a loadable provider.
set_target_properties(modem_host_session PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(modem_host_session PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(modem_host_session PUBLIC modem_project_options Modem::Common)
add_library(ModemTerminal::HostSession ALIAS modem_host_session)

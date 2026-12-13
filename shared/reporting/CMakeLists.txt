# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# The HFLINK report formatter: strings only, no transport anywhere in this
# target. Posting, policy and dedup are the host's, in a separate slice.
add_library(modem_reporting STATIC hflink_report.cpp)
set_target_properties(modem_reporting PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(modem_reporting PUBLIC ${PROJECT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(modem_reporting PRIVATE modem_project_options)
add_library(ModemTerminal::Reporting ALIAS modem_reporting)

# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

add_library(modem_ale_receive STATIC receive_service.cpp receive_decoder.cpp station_profile.cpp baseline_cache.cpp)
# This shared implementation is also linked into a loadable provider.
set_target_properties(modem_ale_receive PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_link_libraries(modem_ale_receive PUBLIC ModemTerminal::HostSession Modem::M141)
target_link_libraries(modem_ale_receive PRIVATE ModemTerminal::FileIO)
add_library(ModemTerminal::AleReceive ALIAS modem_ale_receive)

add_library(terminal_live_ale_route STATIC live_audio_route.cpp)
target_include_directories(terminal_live_ale_route PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(terminal_live_ale_route PUBLIC terminal_audio_fanout)

find_package(Threads REQUIRED)
add_library(modem_ale_replay_input STATIC replay_input.cpp)
target_link_libraries(modem_ale_replay_input PUBLIC ModemTerminal::AleReceive ModemTerminal::FileIO Threads::Threads)
add_library(ModemTerminal::AleReplay ALIAS modem_ale_replay_input)

add_library(modem_ale_replay_report STATIC replay_report.cpp)
target_link_libraries(modem_ale_replay_report PUBLIC ModemTerminal::AleReplay PRIVATE ModemTerminal::FileIO)
add_library(ModemTerminal::AleReplayReport ALIAS modem_ale_replay_report)

add_library(modem_ale_live STATIC live_input.cpp)
target_link_libraries(modem_ale_live PUBLIC ModemTerminal::AleReceive Threads::Threads)
add_library(ModemTerminal::AleLive ALIAS modem_ale_live)

# Scan, link and playback are the portable station core (station_core.cmake,
# included from the root graph). These names keep their consumers' view: the
# scan target still brings the live input, the link target the receive service.
add_library(modem_ale_scan INTERFACE)
target_link_libraries(modem_ale_scan INTERFACE ModemTerminal::AleLive ModemTerminal::AleStationCore)
add_library(ModemTerminal::AleScan ALIAS modem_ale_scan)

add_library(modem_ale_link INTERFACE)
target_link_libraries(modem_ale_link INTERFACE ModemTerminal::AleReceive ModemTerminal::AleStationCore)
add_library(ModemTerminal::AleLink ALIAS modem_ale_link)

# The extraction is usable headlessly, independent of native audio and cycle timing.
add_library(modem_ale_control STATIC control_owner.cpp control_service.cpp)
target_link_libraries(modem_ale_control
    PUBLIC ModemTerminal::AleReceive ModemTerminal::AleReplayReport ModemTerminal::AleLive ModemTerminal::AleLink ModemTerminal::AleScan
    PRIVATE ModemTerminal::Framework Threads::Threads)
add_library(ModemTerminal::AleControl ALIAS modem_ale_control)

# Keep the replay report's existing provenance fields in the shared implementation.
execute_process(COMMAND git rev-parse --short=12 HEAD WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
    OUTPUT_VARIABLE _ale_terminal_revision OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(NOT _ale_terminal_revision)
    set(_ale_terminal_revision "unknown")
endif()
if(NOT ModemCore_REVISION)
    set(ModemCore_REVISION "unknown")
endif()
target_compile_definitions(modem_ale_replay_report PRIVATE
    MODEM_TERMINAL_GIT_REVISION="${_ale_terminal_revision}"
    MODEM_CORE_PACKAGE_REVISION="${ModemCore_REVISION}")

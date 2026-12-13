# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

find_package(Threads REQUIRED)

add_library(terminal_framework STATIC
    identity.cpp
    resource_claim.cpp
    module_registry.cpp
    session_host.cpp
    plugin_supervisor.cpp
    ../shared/audio/audio_supervision.cpp)
target_include_directories(terminal_framework PUBLIC
    ${PROJECT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(terminal_framework
    PUBLIC terminal_module_contract
    PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
add_library(ModemTerminal::Framework ALIAS terminal_framework)

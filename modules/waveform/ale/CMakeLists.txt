# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# The loadable ALE receiver on the coordinated C++ module
# contract. Its object code is never linked into a host or test executable;
# consumers load the actual library through the versioned factory symbol.
find_package(Threads REQUIRED)
add_library(terminal_ale_module MODULE ale_module.cpp)
target_link_libraries(terminal_ale_module PRIVATE terminal_module_contract ModemTerminal::AleReceive Threads::Threads)
set_target_properties(terminal_ale_module PROPERTIES
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES)

if(MODEM_TERMINAL_BUILD_TESTS)
    add_subdirectory("${PROJECT_SOURCE_DIR}/tests/modules/waveform/ale" "${CMAKE_CURRENT_BINARY_DIR}/tests")
endif()

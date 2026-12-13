# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# ST09B Logging: a loadable structured-logging provider on the coordinated
# module contract. The host hands it copied diagnostic records; the provider's
# own worker does all file I/O through the shared DiagnosticFileWriter, so the
# file holds the same JSON lines as the legacy collector. Nothing links its
# objects; consumers load the library through the versioned factory symbol.
find_package(Threads REQUIRED)
add_library(terminal_logging_module MODULE
    logging_module.cpp
    logging_provider.cpp)
target_link_libraries(terminal_logging_module PRIVATE terminal_module_contract ModemTerminal::LoggingBackend Threads::Threads)
set_target_properties(terminal_logging_module PROPERTIES
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES)

if(MODEM_TERMINAL_BUILD_TESTS)
    add_subdirectory("${PROJECT_SOURCE_DIR}/tests/modules/logging" "${CMAKE_CURRENT_BINARY_DIR}/tests")
endif()

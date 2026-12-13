# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# The reusable logging backend: the synchronous host diagnostics collector
# (copied records, filter, counters, file output with rotation) extracted from
# legacy/app. The asynchronous DLL sink and UI integration arrive with the
# ST09 logging provider; this backend stays the single implementation both use.
add_library(modem_logging_backend STATIC host_diagnostics.cpp diagnostic_file_writer.cpp)
# This shared implementation is also linked into a loadable provider.
set_target_properties(modem_logging_backend PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(MSVC)
    # Preserve the existing checked portable C file calls (fopen/fclose).
    set_property(SOURCE host_diagnostics.cpp diagnostic_file_writer.cpp APPEND PROPERTY COMPILE_DEFINITIONS _CRT_SECURE_NO_WARNINGS)
endif()
target_include_directories(modem_logging_backend PUBLIC ${PROJECT_SOURCE_DIR})
target_link_libraries(modem_logging_backend
    PUBLIC Modem::Common
    PRIVATE modem_project_options)
add_library(ModemTerminal::LoggingBackend ALIAS modem_logging_backend)

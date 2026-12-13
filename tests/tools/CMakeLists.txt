# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# An offline host using the application's actual registry. It only loads and
# unloads providers; it never creates/starts one or opens devices/network.
add_executable(terminal_workspace_probe "${CMAKE_CURRENT_LIST_DIR}/visual_studio_probe.cpp")
target_link_libraries(terminal_workspace_probe PRIVATE ModemTerminal::Framework)
target_compile_definitions(terminal_workspace_probe PRIVATE
    TERMINAL_WORKSPACE_QT_CORE="$<TARGET_FILE_NAME:Qt6::Core>"
    TERMINAL_WORKSPACE_QT_GUI="$<TARGET_FILE_NAME:Qt6::Gui>"
    TERMINAL_WORKSPACE_QT_WIDGETS="$<TARGET_FILE_NAME:Qt6::Widgets>"
    TERMINAL_WORKSPACE_QT_PLATFORM="$<TARGET_FILE_NAME:Qt6::QWindowsIntegrationPlugin>")
set_target_properties(terminal_workspace_probe PROPERTIES
    FOLDER Tests RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin/$<CONFIG>")
add_dependencies(terminal_workspace_probe terminal_workspace_runtime ${_terminal_workspace_plugins})

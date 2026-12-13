# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# Opt-in IDE integration over the existing application/provider target graph.
if(NOT MODEM_TERMINAL_DEVELOPMENT_WORKSPACE)
    return()
endif()

find_package(Qt6 6.8.3 EXACT CONFIG REQUIRED COMPONENTS Core Gui Widgets)
set_property(GLOBAL PROPERTY USE_FOLDERS ON)
set_property(DIRECTORY "${PROJECT_SOURCE_DIR}" PROPERTY VS_STARTUP_PROJECT modem_terminal)

set(_terminal_workspace_plugins
    terminal_file_audio_module terminal_native_audio_module terminal_ale_module
    terminal_icom_radio_module terminal_recording_module terminal_logging_module
    terminal_ale_local_station_module terminal_ale_remote_station_module terminal_network_module)
foreach(_target modem_terminal modem_terminal_replay ${_terminal_workspace_plugins})
    if(NOT TARGET ${_target})
        message(FATAL_ERROR "The development workspace requires ${_target}.")
    endif()
    set_target_properties(${_target} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin/$<CONFIG>"
        LIBRARY_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/bin/$<CONFIG>")
endforeach()

# Reject CMake's imported-configuration fallback: Debug must never select a
# Release-only core package. The helper installs distinct debug-postfixed libs.
foreach(_target Modem::Common Modem::M141 Modem::Api RadioControl::RadioControl)
    get_target_property(_type ${_target} TYPE)
    if(NOT _type STREQUAL "INTERFACE_LIBRARY")
        foreach(_config DEBUG RELEASE)
            get_target_property(_location ${_target} IMPORTED_LOCATION_${_config})
            if(NOT _location OR NOT EXISTS "${_location}")
                message(FATAL_ERROR "${_target} needs an installed ${_config} library; prepare distinct Debug/Release dependency installs as described in docs/AI/visual-studio-workspace.md.")
            endif()
        endforeach()
        get_target_property(_debug ${_target} IMPORTED_LOCATION_DEBUG)
        get_target_property(_release ${_target} IMPORTED_LOCATION_RELEASE)
        if(_debug STREQUAL _release)
            message(FATAL_ERROR "${_target} Debug and Release must have distinct libraries.")
        endif()
    endif()
endforeach()

# Debug CRTs are for this development machine only. Do not add them to the
# existing install/distribution rules.
function(terminal_workspace_debug_runtime result)
    set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS "")
    set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP TRUE)
    set(CMAKE_INSTALL_DEBUG_LIBRARIES TRUE)
    set(CMAKE_INSTALL_DEBUG_LIBRARIES_ONLY TRUE)
    set(CMAKE_INSTALL_UCRT_LIBRARIES TRUE)
    include(InstallRequiredSystemLibraries)
    if(NOT CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS)
        message(FATAL_ERROR "Visual Studio debug runtime libraries are required.")
    endif()
    set(${result} "${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS}" PARENT_SCOPE)
endfunction()
terminal_workspace_debug_runtime(_terminal_debug_runtime)
set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP TRUE)
include(InstallRequiredSystemLibraries)
set(_terminal_release_runtime "${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS}")
set(_terminal_workspace_bin "${PROJECT_BINARY_DIR}/bin/$<CONFIG>")
file(GENERATE OUTPUT "${PROJECT_BINARY_DIR}/workspace-runtime-$<CONFIG>.cmake" CONTENT
"set(_files \"$<IF:$<CONFIG:Debug>,${_terminal_debug_runtime},${_terminal_release_runtime}>\")
file(MAKE_DIRECTORY \"${_terminal_workspace_bin}/plugins/platforms\")
file(COPY \${_files} DESTINATION \"${_terminal_workspace_bin}\")
file(COPY \"$<TARGET_FILE:Qt6::Core>\" \"$<TARGET_FILE:Qt6::Gui>\" \"$<TARGET_FILE:Qt6::Widgets>\" \"${PROJECT_SOURCE_DIR}/apps/terminal/qt.conf\" DESTINATION \"${_terminal_workspace_bin}\")
file(COPY \"$<TARGET_FILE:Qt6::QWindowsIntegrationPlugin>\" DESTINATION \"${_terminal_workspace_bin}/plugins/platforms\")
")
add_custom_target(terminal_workspace_runtime
    COMMAND "${CMAKE_COMMAND}" -P "${PROJECT_BINARY_DIR}/workspace-runtime-$<CONFIG>.cmake"
    VERBATIM)
add_dependencies(terminal_st03_runtime terminal_workspace_runtime)
foreach(_target IN LISTS _terminal_workspace_plugins)
    add_dependencies(${_target} terminal_workspace_runtime)
endforeach()
add_dependencies(modem_terminal terminal_workspace_runtime ${_terminal_workspace_plugins})
add_dependencies(modem_terminal_replay terminal_workspace_runtime)
set_target_properties(modem_terminal modem_terminal_replay PROPERTIES
    FOLDER Application
    VS_DEBUGGER_WORKING_DIRECTORY "$<TARGET_FILE_DIR:modem_terminal>"
    VS_DEBUGGER_ENVIRONMENT "QT_PLUGIN_PATH=$<TARGET_FILE_DIR:modem_terminal>/plugins")
set_target_properties(${_terminal_workspace_plugins} PROPERTIES FOLDER Plugins)
set_target_properties(terminal_workspace_runtime terminal_st03_runtime PROPERTIES FOLDER Framework)

include("${PROJECT_SOURCE_DIR}/tests/tools/CMakeLists.txt")

function(terminal_workspace_folders directory)
    get_property(_targets DIRECTORY "${directory}" PROPERTY BUILDSYSTEM_TARGETS)
    foreach(_target IN LISTS _targets)
        get_target_property(_folder ${_target} FOLDER)
        if(NOT _folder)
            if(_target MATCHES "test|fake|synthetic|previous_factory|Catch2")
                set_target_properties(${_target} PROPERTIES FOLDER Tests EXCLUDE_FROM_DEFAULT_BUILD TRUE)
            else()
                set_target_properties(${_target} PROPERTIES FOLDER Framework)
            endif()
        endif()
    endforeach()
    get_property(_directories DIRECTORY "${directory}" PROPERTY SUBDIRECTORIES)
    foreach(_subdir IN LISTS _directories)
        terminal_workspace_folders("${_subdir}")
    endforeach()
endfunction()
terminal_workspace_folders("${PROJECT_SOURCE_DIR}")

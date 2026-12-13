# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

if(NOT MODEM_TERMINAL_BUILD_SHELL_ONLY)
    find_package(Threads REQUIRED)
    add_library(terminal_operator_controller STATIC
        operator_controller.cpp audio_settings_store.cpp radio_session.cpp radio_settings_store.cpp station_runtime.cpp station_session.cpp modem_panel_projection.cpp
        ale_exchange_history.cpp exchange_history_writer.cpp station_event_adapter.cpp reception_intake.cpp station_host_services.cpp station_settings_store.cpp
        logging_settings_store.cpp operator_log_records.cpp reception_journal.cpp reception_history.cpp local_lqa_history.cpp received_message_history.cpp
        hflink_observation.cpp reporting_settings_store.cpp reporting_service.cpp answer_policy_store.cpp tx_permission_store.cpp
        recording_collection.cpp recording_settings_store.cpp supervision_journal.cpp modem_backend_store.cpp settings_sync.cpp
        modem_radio_session.cpp modem_radio_panel.cpp)
    target_include_directories(terminal_operator_controller PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(terminal_operator_controller PUBLIC terminal_replay_session ModemTerminal::StationStore ModemTerminal::Reporting Modem::Common PRIVATE terminal_live_ale_route Modem::Api ModemTerminal::StationEngine ModemTerminal::AleLink ModemTerminal::AleScan ModemTerminal::FileIO ModemTerminal::LoggingBackend Threads::Threads)

    if(MODEM_TERMINAL_BUILD_TESTS)
        include("${PROJECT_SOURCE_DIR}/tests/apps/terminal/OperatorTests.cmake")
    endif()

    if(NOT MODEM_TERMINAL_BUILD_OPERATOR)
        return()
    endif()
endif()

find_package(Qt6 6.4 CONFIG REQUIRED COMPONENTS Core Gui Widgets)
foreach(_component Core Gui Widgets)
    get_target_property(_type Qt6::${_component} TYPE)
    if(NOT _type STREQUAL "SHARED_LIBRARY")
        message(FATAL_ERROR "The standalone shell requires a shared Qt 6 SDK (${_component}).")
    endif()
endforeach()

# The shell-only graph never loads Modem::RuntimeOptions.
add_library(terminal_shell_options INTERFACE)
target_compile_features(terminal_shell_options INTERFACE cxx_std_23)
if(MSVC)
    # Remove CMake's default exception flag only from this application directory.
    string(REGEX REPLACE "(^| )/EHsc( |$)" " " CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    target_compile_options(terminal_shell_options INTERFACE /W4 /WX /permissive- /GR- /EHs-c-)
else()
    target_compile_options(terminal_shell_options INTERFACE
        -Wall -Wextra -Wpedantic -Werror -fno-exceptions -fno-rtti)
endif()

add_library(terminal_shell STATIC terminal_window.cpp)
target_link_libraries(terminal_shell
    PUBLIC Qt6::Core Qt6::Gui Qt6::Widgets
    PRIVATE terminal_shell_options)

qt6_add_executable(modem_terminal WIN32 MACOSX_BUNDLE main.cpp)
target_link_libraries(modem_terminal PRIVATE terminal_shell terminal_shell_options)
if(MODEM_TERMINAL_BUILD_OPERATOR)
    target_sources(terminal_shell PRIVATE
        audio_settings_view.cpp audio_setup_view.cpp audio_workspace.cpp modem_workspace.cpp operator_workspace.cpp station_settings_dialog.cpp
        radio_settings_page.cpp radio_workspace.cpp modem_radio_page.cpp recording_workspace.cpp
        logging_settings_page.cpp logging_workspace.cpp local_lqa_workspace.cpp exchange_history_view.cpp received_messages_workspace.cpp
        reporting_settings_page.cpp reporting_workspace.cpp
        contact_directory_page.cpp contact_picker.cpp amd_presets_page.cpp amd_preset_picker.cpp)
    target_link_libraries(terminal_shell PUBLIC terminal_operator_controller PRIVATE ModemTerminal::NativeSerial)
    # The diagnostic API defines DiagnosticService::emit.
    target_compile_definitions(terminal_shell PUBLIC MODEM_TERMINAL_OPERATOR=1 QT_NO_KEYWORDS)
    target_compile_definitions(modem_terminal PRIVATE
        TERMINAL_FILE_AUDIO_LIBRARY="$<TARGET_FILE_NAME:terminal_file_audio_module>"
        TERMINAL_ALE_LIBRARY="$<TARGET_FILE_NAME:terminal_ale_module>"
        TERMINAL_ALE_LOCAL_LIBRARY="$<TARGET_FILE_NAME:terminal_ale_local_station_module>"
        TERMINAL_RECORDING_LIBRARY="$<TARGET_FILE_NAME:terminal_recording_module>"
        TERMINAL_LOGGING_LIBRARY="$<TARGET_FILE_NAME:terminal_logging_module>")
    set_target_properties(modem_terminal PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/ST03 package")
    add_dependencies(modem_terminal terminal_file_audio_module terminal_ale_module terminal_ale_local_station_module terminal_recording_module terminal_logging_module)
    set_target_properties(terminal_recording_module terminal_logging_module terminal_ale_local_station_module PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/ST03 package"
        LIBRARY_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/ST03 package")
    install(TARGETS terminal_recording_module terminal_logging_module terminal_ale_local_station_module RUNTIME DESTINATION bin LIBRARY DESTINATION bin)
    if(MODEM_TERMINAL_BUILD_NETWORK)
        # Optional: without it the Reporting tab says the provider is absent.
        target_compile_definitions(modem_terminal PRIVATE TERMINAL_NETWORK_LIBRARY="$<TARGET_FILE_NAME:terminal_network_module>")
        add_dependencies(modem_terminal terminal_network_module)
        set_target_properties(terminal_network_module PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/ST03 package"
            LIBRARY_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/ST03 package")
    endif()
    if(WIN32)
        target_compile_definitions(modem_terminal PRIVATE
            TERMINAL_NATIVE_AUDIO_LIBRARY="$<TARGET_FILE_NAME:terminal_native_audio_module>")
        set_target_properties(terminal_native_audio_module PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/ST03 package"
            LIBRARY_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/ST03 package")
        add_dependencies(modem_terminal terminal_native_audio_module)
        install(TARGETS terminal_native_audio_module RUNTIME DESTINATION bin LIBRARY DESTINATION bin)
    endif()
    # The remote ALE station provider for an embedded modem on a COM port. The package
    # ships it beside the local station module; the application loads it by name when
    # the operator selects the embedded modem.
    if(TARGET terminal_ale_remote_station_module)
        target_compile_definitions(modem_terminal PRIVATE
            TERMINAL_ALE_REMOTE_LIBRARY="$<TARGET_FILE_NAME:terminal_ale_remote_station_module>")
        set_target_properties(terminal_ale_remote_station_module PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/ST03 package"
            LIBRARY_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/ST03 package")
        add_dependencies(modem_terminal terminal_ale_remote_station_module)
        install(TARGETS terminal_ale_remote_station_module RUNTIME DESTINATION bin LIBRARY DESTINATION bin)
    endif()
    # The real Icom CI-V Radio provider over the OS serial port. It exists
    # wherever the native serial target does; the package ships it beside the
    # other providers and the application loads it by name.
    if(TARGET terminal_icom_radio_module)
        target_compile_definitions(modem_terminal PRIVATE
            TERMINAL_ICOM_RADIO_LIBRARY="$<TARGET_FILE_NAME:terminal_icom_radio_module>")
        set_target_properties(terminal_icom_radio_module PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/ST03 package"
            LIBRARY_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/ST03 package")
        add_dependencies(modem_terminal terminal_icom_radio_module)
        install(TARGETS terminal_icom_radio_module RUNTIME DESTINATION bin LIBRARY DESTINATION bin)
    endif()
endif()
if(WIN32 AND MSVC)
    # Release packaging is app-local. Use only the needed Qt modules and the
    # native toolkit plugin from the same SDK.
    get_property(_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
    string(TOLOWER "${CMAKE_BUILD_TYPE}" _build_type)
    if(NOT _multi_config AND NOT _build_type MATCHES "^(release|relwithdebinfo|minsizerel)$")
        install(CODE [[message(FATAL_ERROR "Configure the Windows shell with CMAKE_BUILD_TYPE=Release before installing.")]])
    endif()
    install(CODE [[
        string(TOLOWER "${CMAKE_INSTALL_CONFIG_NAME}" _install_config)
        if(NOT _install_config MATCHES "^(release|relwithdebinfo|minsizerel)$")
            message(FATAL_ERROR "Install the Windows shell from a release configuration.")
        endif()
    ]])
    set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP TRUE)
    include(InstallRequiredSystemLibraries)
    if(NOT CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS)
        install(CODE [[message(FATAL_ERROR "The Visual C++ release redistributable was not found at configure time.")]])
    endif()
endif()

install(TARGETS modem_terminal RUNTIME DESTINATION bin BUNDLE DESTINATION .)
if(WIN32 AND MSVC)
    install(FILES
        "$<TARGET_FILE:Qt6::Core>"
        "$<TARGET_FILE:Qt6::Gui>"
        "$<TARGET_FILE:Qt6::Widgets>"
        qt.conf
        ${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS}
        DESTINATION bin)
    install(FILES "$<TARGET_FILE:Qt6::QWindowsIntegrationPlugin>"
        DESTINATION bin/plugins/platforms)
endif()

if(MODEM_TERMINAL_BUILD_TESTS)
    include("${PROJECT_SOURCE_DIR}/tests/apps/terminal/QtViews.cmake")
endif()

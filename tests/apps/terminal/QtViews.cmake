# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

if(MODEM_TERMINAL_BUILD_TESTS AND MODEM_TERMINAL_BUILD_SHELL_ONLY)
    add_executable(terminal_shell_tests "${CMAKE_CURRENT_LIST_DIR}/terminal_shell_tests.cpp")
    target_include_directories(terminal_shell_tests PRIVATE "${PROJECT_SOURCE_DIR}/apps/terminal")
    target_link_libraries(terminal_shell_tests PRIVATE terminal_shell terminal_shell_options)
    add_test(NAME "standalone-st04: empty shell lifecycle" COMMAND terminal_shell_tests)
    set_tests_properties("standalone-st04: empty shell lifecycle" PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
        LABELS "standalone-terminal;standalone-st04"
        TIMEOUT 10)
elseif(MODEM_TERMINAL_BUILD_TESTS AND MODEM_TERMINAL_BUILD_OPERATOR)
    add_executable(terminal_station_settings_tests "${CMAKE_CURRENT_LIST_DIR}/station_settings_tests.cpp")
    target_link_libraries(terminal_station_settings_tests PRIVATE terminal_shell terminal_shell_options)
    add_test(NAME "standalone-st04: station settings draft and apply" COMMAND terminal_station_settings_tests)
    set_tests_properties("standalone-st04: station settings draft and apply" PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
        LABELS "standalone-terminal;standalone-st04"
        TIMEOUT 10)

    add_executable(terminal_radio_workspace_tests "${CMAKE_CURRENT_LIST_DIR}/radio_workspace_tests.cpp")
    target_link_libraries(terminal_radio_workspace_tests PRIVATE terminal_shell terminal_shell_options)
    add_test(NAME "standalone-st06: radio tab and settings page" COMMAND terminal_radio_workspace_tests)
    set_tests_properties("standalone-st06: radio tab and settings page" PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
        LABELS "standalone-terminal;standalone-st06"
        TIMEOUT 10)

    add_executable(terminal_recording_view_tests "${CMAKE_CURRENT_LIST_DIR}/recording_view_tests.cpp")
    target_link_libraries(terminal_recording_view_tests PRIVATE terminal_shell terminal_shell_options)
    add_test(NAME "standalone-recording: RX and TX workspace and typed transport" COMMAND terminal_recording_view_tests)
    set_tests_properties("standalone-recording: RX and TX workspace and typed transport" PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
        LABELS "standalone-terminal;standalone-recording"
        TIMEOUT 10)

    add_executable(terminal_logging_view_tests "${CMAKE_CURRENT_LIST_DIR}/logging_view_tests.cpp")
    target_link_libraries(terminal_logging_view_tests PRIVATE terminal_shell terminal_shell_options)
    add_test(NAME "standalone-logging: copied records and logging settings" COMMAND terminal_logging_view_tests)
    set_tests_properties("standalone-logging: copied records and logging settings" PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
        LABELS "standalone-terminal;standalone-logging"
        TIMEOUT 10)

    add_executable(terminal_reporting_view_tests "${CMAKE_CURRENT_LIST_DIR}/reporting_view_tests.cpp")
    target_link_libraries(terminal_reporting_view_tests PRIVATE terminal_shell terminal_shell_options)
    add_test(NAME "standalone-st11: Reporting tab and settings page" COMMAND terminal_reporting_view_tests)
    set_tests_properties("standalone-st11: Reporting tab and settings page" PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
        LABELS "standalone-terminal;standalone-st11"
        TIMEOUT 10)

    add_executable(terminal_local_lqa_view_tests "${CMAKE_CURRENT_LIST_DIR}/local_lqa_view_tests.cpp")
    target_link_libraries(terminal_local_lqa_view_tests PRIVATE terminal_shell terminal_shell_options)
    add_test(NAME "standalone-st04: local ALE receive quality view" COMMAND terminal_local_lqa_view_tests)
    set_tests_properties("standalone-st04: local ALE receive quality view" PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
        LABELS "standalone-terminal;standalone-st04"
        TIMEOUT 10)

    add_executable(terminal_received_messages_view_tests "${CMAKE_CURRENT_LIST_DIR}/received_messages_view_tests.cpp")
    target_link_libraries(terminal_received_messages_view_tests PRIVATE terminal_shell terminal_shell_options)
    add_test(NAME "standalone-st04: received messages view" COMMAND terminal_received_messages_view_tests)
    set_tests_properties("standalone-st04: received messages view" PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
        LABELS "standalone-terminal;standalone-st04;standalone-f53"
        TIMEOUT 10)

    add_executable(terminal_contact_view_tests "${CMAKE_CURRENT_LIST_DIR}/contact_view_tests.cpp")
    target_link_libraries(terminal_contact_view_tests PRIVATE terminal_shell terminal_shell_options)
    add_test(NAME "standalone-st04: saved contact editor and picker" COMMAND terminal_contact_view_tests)
    add_executable(terminal_amd_preset_view_tests "${CMAKE_CURRENT_LIST_DIR}/amd_preset_view_tests.cpp")
    target_link_libraries(terminal_amd_preset_view_tests PRIVATE terminal_shell terminal_shell_options)
    add_test(NAME "standalone-st04: AMD preset editor and picker" COMMAND terminal_amd_preset_view_tests)
    set_tests_properties(
        "standalone-st04: saved contact editor and picker"
        "standalone-st04: AMD preset editor and picker"
        PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
        LABELS "standalone-terminal;standalone-st04"
        TIMEOUT 10)

    add_executable(terminal_audio_view_tests "${CMAKE_CURRENT_LIST_DIR}/audio_view_tests.cpp")
    target_link_libraries(terminal_audio_view_tests PRIVATE terminal_shell terminal_shell_options)
    add_test(NAME "standalone-st07b: audio view composition and bindings" COMMAND terminal_audio_view_tests)
    set_tests_properties("standalone-st07b: audio view composition and bindings" PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
        LABELS "standalone-terminal;standalone-st07b"
        TIMEOUT 10)
    add_executable(terminal_modem_view_tests "${CMAKE_CURRENT_LIST_DIR}/modem_view_tests.cpp")
    target_link_libraries(terminal_modem_view_tests PRIVATE terminal_shell terminal_shell_options)
    add_test(NAME "remote-serial: Modem tab view and bindings" COMMAND terminal_modem_view_tests)
    set_tests_properties("remote-serial: Modem tab view and bindings" PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
        LABELS "standalone-terminal;remote-serial"
        TIMEOUT 10)

    # The Radio tab of an embedded modem: the page alone, then the window's
    # choice between the PC's radio page and the modem's.
    add_executable(terminal_modem_radio_page_tests "${CMAKE_CURRENT_LIST_DIR}/modem_radio_page_tests.cpp")
    target_link_libraries(terminal_modem_radio_page_tests PRIVATE terminal_shell terminal_shell_options)
    if(TARGET terminal_ale_remote_station_module)
        target_compile_definitions(terminal_modem_radio_page_tests PRIVATE
            TERMINAL_ALE_REMOTE_LIBRARY="$<TARGET_FILE:terminal_ale_remote_station_module>")
        add_dependencies(terminal_modem_radio_page_tests terminal_ale_remote_station_module)
    endif()
    add_test(NAME "standalone-st06: the modem's radio page and the Radio tab by station" COMMAND terminal_modem_radio_page_tests)
    set_tests_properties("standalone-st06: the modem's radio page and the Radio tab by station" PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
        LABELS "standalone-terminal;standalone-st06"
        TIMEOUT 30)
endif()

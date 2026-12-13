# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

if(MODEM_TERMINAL_BUILD_TESTS)
    add_executable(terminal_operator_tests
        "${CMAKE_CURRENT_LIST_DIR}/operator_controller_tests.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/audio_settings_store_tests.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/radio_settings_store_tests.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/logging_settings_store_tests.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/operator_log_records_tests.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/reception_journal_tests.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/reception_history_tests.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/local_lqa_history_tests.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/ale_exchange_history_tests.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/station_event_adapter_tests.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/reception_intake_tests.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/station_phase_mapping_tests.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/station_settings_store_tests.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/received_message_history_tests.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/answer_policy_store_tests.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/tx_permission_store_tests.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/recording_collection_tests.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/settings_sync_tests.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/modem_radio_session_tests.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/modem_radio_panel_tests.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/modem_backend_store_tests.cpp")
    target_link_libraries(terminal_operator_tests PRIVATE terminal_operator_controller ModemTerminal::FileIO Catch2::Catch2WithMain)
    target_compile_definitions(terminal_operator_tests PRIVATE
        TERMINAL_FILE_AUDIO_LIBRARY="$<TARGET_FILE_NAME:terminal_file_audio_module>"
        TERMINAL_ALE_LIBRARY="$<TARGET_FILE_NAME:terminal_ale_module>"
        TERMINAL_ALE_LOCAL_LIBRARY="$<TARGET_FILE:terminal_ale_local_station_module>"
        TERMINAL_NATIVE_AUDIO_TEST_LIBRARY="$<TARGET_FILE:terminal_native_audio_fake_module>"
        TERMINAL_RECORDING_TEST_LIBRARY="$<TARGET_FILE:terminal_recording_module>"
        TERMINAL_LOGGING_TEST_LIBRARY="$<TARGET_FILE:terminal_logging_module>"
        TERMINAL_LOCAL_LQA_TEST_RADIO="$<TARGET_FILE:terminal_icom_radio_fake_module>")
    if(MSVC)
        # CTest provides the recording path via the checked portable API.
        target_compile_definitions(terminal_operator_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
    if(TARGET terminal_ale_remote_station_module)
        # The Modem tab's controller side, with the remote station module loaded.
        target_sources(terminal_operator_tests PRIVATE "${CMAKE_CURRENT_LIST_DIR}/modem_controller_tests.cpp")
        target_compile_definitions(terminal_operator_tests PRIVATE
            TERMINAL_ALE_REMOTE_LIBRARY="$<TARGET_FILE:terminal_ale_remote_station_module>")
        add_dependencies(terminal_operator_tests terminal_ale_remote_station_module)
    endif()
    add_dependencies(terminal_operator_tests terminal_file_audio_module terminal_ale_module terminal_ale_local_station_module terminal_native_audio_fake_module terminal_recording_module terminal_logging_module terminal_icom_radio_fake_module)
    set_target_properties(terminal_operator_tests PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/ST03 package")

    catch_discover_tests(terminal_operator_tests TEST_PREFIX "standalone-st04: "
        TEST_SPEC "~[local-lqa-live]"
        ADD_TAGS_AS_LABELS
        DISCOVERY_MODE PRE_TEST
        WORKING_DIRECTORY "$<TARGET_FILE_DIR:terminal_file_audio_module>"
        PROPERTIES ENVIRONMENT "TERMINAL_ST04_WAV=${TERMINAL_ST03_ION2G_WAV}" TIMEOUT 25)
    # The live fixture receives the 19-second WAV twice, then scans through at least 65 RF fences.
    catch_discover_tests(terminal_operator_tests TEST_PREFIX "standalone-st04: "
        TEST_SPEC "[local-lqa-live]"
        ADD_TAGS_AS_LABELS
        DISCOVERY_MODE PRE_TEST
        WORKING_DIRECTORY "$<TARGET_FILE_DIR:terminal_file_audio_module>"
        PROPERTIES ENVIRONMENT "TERMINAL_ST04_WAV=${TERMINAL_ST03_ION2G_WAV}" TIMEOUT 70)

    # ST11 reporting: the observation mapper and the Reporting preferences.
    # Portable, no Qt and no network.
    add_executable(terminal_reporting_tests
        "${CMAKE_CURRENT_LIST_DIR}/hflink_observation_tests.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/reporting_settings_store_tests.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/reporting_service_tests.cpp")
    target_link_libraries(terminal_reporting_tests PRIVATE terminal_operator_controller ModemTerminal::FileIO Modem::Api Catch2::Catch2WithMain)
    catch_discover_tests(terminal_reporting_tests TEST_PREFIX "standalone-st11: "
        ADD_TAGS_AS_LABELS
        DISCOVERY_MODE PRE_TEST
        PROPERTIES TIMEOUT 25)

    if(TARGET modem_remote_client)
        # The embedded reporting path: the remote provider against a stand-in
        # modem, the reception intake and the reporting service, into a fake
        # HTTP port. No COM port, no socket, nothing posted.
        add_executable(terminal_embedded_reporting_tests "${CMAKE_CURRENT_LIST_DIR}/embedded_reporting_path_tests.cpp")
        target_link_libraries(terminal_embedded_reporting_tests PRIVATE terminal_operator_controller ModemTerminal::RemoteClient ModemTerminal::FileIO Modem::Api Catch2::Catch2WithMain)
        target_include_directories(terminal_embedded_reporting_tests PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../../modules/station/ale_remote")
        catch_discover_tests(terminal_embedded_reporting_tests TEST_PREFIX "standalone-st11: "
            ADD_TAGS_AS_LABELS
            DISCOVERY_MODE PRE_TEST
            PROPERTIES TIMEOUT 25)

        # The embedded radio path: the radio session and the remote provider
        # against a stand-in modem that answers ReadRadio and ApplyRadio as the
        # firmware does. No COM port, and no radio or audio device of this PC.
        add_executable(terminal_embedded_radio_tests "${CMAKE_CURRENT_LIST_DIR}/modem_radio_path_tests.cpp")
        target_link_libraries(terminal_embedded_radio_tests PRIVATE terminal_operator_controller ModemTerminal::RemoteClient Catch2::Catch2WithMain)
        target_include_directories(terminal_embedded_radio_tests PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../../modules/station/ale_remote")
        catch_discover_tests(terminal_embedded_radio_tests TEST_PREFIX "standalone-st06d: "
            ADD_TAGS_AS_LABELS
            DISCOVERY_MODE PRE_TEST
            PROPERTIES TIMEOUT 25)
    endif()
endif()

if(MODEM_TERMINAL_BUILD_TESTS AND TARGET terminal_icom_radio_fake_module)
    add_executable(terminal_radio_session_tests "${CMAKE_CURRENT_LIST_DIR}/radio_session_tests.cpp")
    target_link_libraries(terminal_radio_session_tests PRIVATE terminal_operator_controller Catch2::Catch2WithMain)
    target_compile_definitions(terminal_radio_session_tests PRIVATE
        TERMINAL_ICOM_RADIO_FAKE_MODULE="$<TARGET_FILE_NAME:terminal_icom_radio_fake_module>")
    add_dependencies(terminal_radio_session_tests terminal_icom_radio_fake_module)
    set_target_properties(terminal_radio_session_tests PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:terminal_icom_radio_fake_module>")
    catch_discover_tests(terminal_radio_session_tests TEST_PREFIX "standalone-st06d: "
        ADD_TAGS_AS_LABELS
        DISCOVERY_MODE PRE_TEST
        WORKING_DIRECTORY "$<TARGET_FILE_DIR:terminal_icom_radio_fake_module>"
        PROPERTIES TIMEOUT 30)

    add_executable(terminal_operator_demo_tests "${CMAKE_CURRENT_LIST_DIR}/operator_demo_tests.cpp")
    target_link_libraries(terminal_operator_demo_tests PRIVATE terminal_operator_controller Catch2::Catch2WithMain)
    target_compile_definitions(terminal_operator_demo_tests PRIVATE
        TERMINAL_DEMO_NATIVE_AUDIO_LIBRARY="$<TARGET_FILE:terminal_native_audio_fake_module>"
        TERMINAL_DEMO_ALE_LIBRARY="$<TARGET_FILE:terminal_ale_module>"
        TERMINAL_DEMO_STATION_LIBRARY="$<TARGET_FILE:terminal_ale_local_station_module>"
        TERMINAL_DEMO_RADIO_LIBRARY="$<TARGET_FILE:terminal_icom_radio_fake_module>")
    if(MSVC)
        target_compile_definitions(terminal_operator_demo_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
    add_dependencies(terminal_operator_demo_tests terminal_native_audio_fake_module terminal_ale_module terminal_ale_local_station_module terminal_icom_radio_fake_module)
    catch_discover_tests(terminal_operator_demo_tests TEST_PREFIX "standalone-st08: "
        ADD_TAGS_AS_LABELS
        DISCOVERY_MODE PRE_TEST
        PROPERTIES ENVIRONMENT "TERMINAL_ST07B_SOFTWARE_PEER=BRAVO" TIMEOUT 60)
endif()

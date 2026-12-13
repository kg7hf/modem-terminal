# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

add_executable(ale_control_tests control_service_tests.cpp)
if(MSVC)
    # The fixed-size ALE test fixtures need a larger test-thread reserve.
    target_link_options(ale_control_tests PRIVATE /STACK:8388608)
endif()
target_link_libraries(ale_control_tests PRIVATE ModemTerminal::AleControl Catch2::Catch2WithMain)

if(MINGW)
    # Catch2 discovers this executable in both legacy-on and legacy-off builds.
    get_filename_component(_compiler_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
    set(_ale_control_runtime)
    foreach(dll libstdc++-6.dll libgcc_s_seh-1.dll libwinpthread-1.dll)
        list(APPEND _ale_control_runtime "${_compiler_dir}/${dll}")
    endforeach()
    add_custom_command(TARGET ale_control_tests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_ale_control_runtime} "$<TARGET_FILE_DIR:ale_control_tests>"
        VERBATIM)
endif()

catch_discover_tests(ale_control_tests TEST_PREFIX "ale_control: " ADD_TAGS_AS_LABELS)

# The link controller in every graph, legacy on or off: the existing call and
# directed-LQA cases with the ST08B message-call cases.
add_executable(ale_link_controller_tests
    ${PROJECT_SOURCE_DIR}/tests/shared/ale/ale_link_controller_tests.cpp
    ale_link_message_tests.cpp)
target_link_libraries(ale_link_controller_tests PRIVATE ModemTerminal::AleLink Catch2::Catch2WithMain)
if(MINGW)
    add_custom_command(TARGET ale_link_controller_tests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_ale_control_runtime} "$<TARGET_FILE_DIR:ale_link_controller_tests>"
        VERBATIM)
endif()
catch_discover_tests(ale_link_controller_tests TEST_PREFIX "ale_link_controller: " ADD_TAGS_AS_LABELS)

# Existing shared regressions are available with legacy enabled or disabled.
add_executable(ale_receive_service_tests ale_receive_service_tests.cpp)

target_link_libraries(ale_receive_service_tests PRIVATE ModemTerminal::AleReceive Catch2::Catch2WithMain)

add_executable(ale_receive_decoder_tests ale_receive_decoder_tests.cpp ale_baseline_cache_tests.cpp)

target_link_libraries(ale_receive_decoder_tests PRIVATE ModemTerminal::AleReceive Catch2::Catch2WithMain)

add_executable(ale_replay_tests ale_replay_tests.cpp)

target_link_libraries(ale_replay_tests PRIVATE ModemTerminal::AleReplay Catch2::Catch2WithMain)

add_executable(ale_station_profile_tests ale_station_profile_tests.cpp)

target_link_libraries(ale_station_profile_tests PRIVATE ModemTerminal::AleReceive ModemTerminal::FileIO Catch2::Catch2WithMain)

add_executable(ale_live_tests ale_live_tests.cpp)

target_link_libraries(ale_live_tests PRIVATE ModemTerminal::AleLive ModemTerminal::FileIO Catch2::Catch2WithMain)

add_executable(ale_quality_history_tests ale_quality_history_tests.cpp)

target_link_libraries(ale_quality_history_tests PRIVATE ModemTerminal::AleReceive Catch2::Catch2WithMain)

add_executable(ale_scan_tests ale_scan_tests.cpp ale_scan_capture_tests.cpp)

target_link_libraries(ale_scan_tests PRIVATE ModemTerminal::AleScan Catch2::Catch2WithMain)

add_executable(ale_replay_report_tests ale_replay_report_tests.cpp)

target_link_libraries(ale_replay_report_tests PRIVATE ModemTerminal::AleReplayReport Catch2::Catch2WithMain)

add_executable(ale_link_tests ale_link_controller_tests.cpp ale_link_playback_tests.cpp
    ale_tx_waveform_tests.cpp ale_live_protocol_tests.cpp)

target_link_libraries(ale_link_tests PRIVATE ModemTerminal::AleLink ModemTerminal::AleLive ModemTerminal::FileIO Catch2::Catch2WithMain)

if(MSVC)
    # These retained fixture tests read an optional path through checked getenv.
    foreach(_fixture_test ale_receive_decoder_tests ale_live_tests ale_link_tests)
        target_compile_definitions(${_fixture_test} PRIVATE _CRT_SECURE_NO_WARNINGS)
    endforeach()
    unset(_fixture_test)
endif()

# Preserve the retained executable paths and matching MinGW runtime after relocation.
foreach(_shared_test ale_receive_service_tests ale_receive_decoder_tests ale_replay_tests ale_station_profile_tests ale_live_tests ale_quality_history_tests ale_scan_tests ale_replay_report_tests ale_link_tests)
    set_target_properties(${_shared_test} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
    if(MINGW)
        get_filename_component(_compiler_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
        foreach(_dll libstdc++-6.dll libgcc_s_seh-1.dll libwinpthread-1.dll)
            if(EXISTS "${_compiler_dir}/${_dll}")
                add_custom_command(TARGET ${_shared_test} POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_compiler_dir}/${_dll}" "$<TARGET_FILE_DIR:${_shared_test}>"
                    VERBATIM)
            endif()
        endforeach()
    endif()
endforeach()
unset(_shared_test)
unset(_compiler_dir)
unset(_dll)

catch_discover_tests(ale_receive_service_tests TEST_PREFIX "ale_receive_service: " ADD_TAGS_AS_LABELS)
catch_discover_tests(ale_receive_decoder_tests TEST_PREFIX "ale_receive_decoder: " ADD_TAGS_AS_LABELS)
catch_discover_tests(ale_replay_tests TEST_PREFIX "ale_replay: " ADD_TAGS_AS_LABELS)
catch_discover_tests(ale_station_profile_tests TEST_PREFIX "ale_station_profile: " ADD_TAGS_AS_LABELS)
catch_discover_tests(ale_live_tests TEST_PREFIX "ale_live: " ADD_TAGS_AS_LABELS)
catch_discover_tests(ale_quality_history_tests TEST_PREFIX "ale_quality_history: " ADD_TAGS_AS_LABELS)
catch_discover_tests(ale_scan_tests TEST_PREFIX "ale_scan: " ADD_TAGS_AS_LABELS)
catch_discover_tests(ale_replay_report_tests TEST_PREFIX "ale_replay_report: " ADD_TAGS_AS_LABELS)
catch_discover_tests(ale_link_tests TEST_PREFIX "ale_link: " ADD_TAGS_AS_LABELS)

set(MODEM_ALE_ION2G_VECTOR "" CACHE FILEPATH "Optional existing independent 48 kHz PCM16 ALE recording")
if(MODEM_ALE_ION2G_VECTOR)
    if(NOT EXISTS "${MODEM_ALE_ION2G_VECTOR}")
        message(FATAL_ERROR "MODEM_ALE_ION2G_VECTOR must name an existing recording")
    endif()
    add_test(NAME "ale_receive_decoder: independent ION2G recording" COMMAND ale_receive_decoder_tests "[.independent]")
    set_tests_properties("ale_receive_decoder: independent ION2G recording" PROPERTIES
        LABELS "ale-terminal;ale-p01"
        ENVIRONMENT "MODEM_ALE_ION2G_VECTOR=${MODEM_ALE_ION2G_VECTOR}")
    add_test(NAME "ale_live: independent ION2G mock capture" COMMAND ale_live_tests "[.independent]")
    set_tests_properties("ale_live: independent ION2G mock capture" PROPERTIES
        LABELS "ale-terminal;ale-p05"
        ENVIRONMENT "MODEM_ALE_ION2G_VECTOR=${MODEM_ALE_ION2G_VECTOR}")
    add_test(NAME "ale_link: independent native buffer retirement" COMMAND ale_link_tests "[.protocol_fixture]")
    set_tests_properties("ale_link: independent native buffer retirement" PROPERTIES
        LABELS "ale-terminal;ale-p09"
        ENVIRONMENT "MODEM_ALE_ION2G_VECTOR=${MODEM_ALE_ION2G_VECTOR}")
    if(WIN32)
        get_filename_component(_compiler_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
        set_tests_properties(
            "ale_receive_decoder: independent ION2G recording"
            "ale_live: independent ION2G mock capture"
            "ale_link: independent native buffer retirement"
            PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_compiler_dir}")
        unset(_compiler_dir)
    endif()
endif()

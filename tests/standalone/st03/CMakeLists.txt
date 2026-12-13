# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

set(TERMINAL_ST03_ION2G_WAV "" CACHE FILEPATH "Required independent ION2G WAV for the ST03 replay tests")

add_executable(terminal_st03_tests replay_tests.cpp)
target_link_libraries(terminal_st03_tests PRIVATE terminal_replay_session ModemTerminal::FileIO Catch2::Catch2WithMain)
add_dependencies(terminal_st03_tests modem_terminal_replay)
if(MSVC)
    # CTest supplies the recording path through checked getenv.
    target_compile_definitions(terminal_st03_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
set_target_properties(terminal_st03_tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/ST03 package")

target_compile_definitions(terminal_st03_tests PRIVATE
    TERMINAL_FILE_AUDIO_LIBRARY="$<TARGET_FILE_NAME:terminal_file_audio_module>"
    TERMINAL_ALE_LIBRARY="$<TARGET_FILE_NAME:terminal_ale_module>")
catch_discover_tests(terminal_st03_tests TEST_PREFIX "standalone-st03: "
    TEST_SPEC "[standalone-st03]"
    DISCOVERY_MODE PRE_TEST
    WORKING_DIRECTORY "$<TARGET_FILE_DIR:modem_terminal_replay>"
    ADD_TAGS_AS_LABELS
    PROPERTIES ENVIRONMENT "TERMINAL_ST03_WAV=${TERMINAL_ST03_ION2G_WAV}" TIMEOUT 30)

add_test(NAME "standalone-st03: CLI reports match and mismatch from loaded providers"
    COMMAND ${CMAKE_COMMAND}
        "-DREPLAY_EXE=$<TARGET_FILE:modem_terminal_replay>"
        "-DPACKAGE_DIR=$<TARGET_FILE_DIR:modem_terminal_replay>"
        "-DINPUT_WAV=${TERMINAL_ST03_ION2G_WAV}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cli_gate.cmake")
set_tests_properties("standalone-st03: CLI reports match and mismatch from loaded providers" PROPERTIES
    LABELS "standalone-terminal;standalone-st03"
    TIMEOUT 30)

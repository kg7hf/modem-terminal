# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# Exercise the coordinated provider as a loadable library over fake endpoints.
add_executable(terminal_audio_host_tests audio_host_tests.cpp audio_tx_tap_tests.cpp)
target_link_libraries(terminal_audio_host_tests PRIVATE terminal_live_ale_route ModemTerminal::FileIO Catch2::Catch2WithMain)
add_dependencies(terminal_audio_host_tests terminal_native_audio_fake_module terminal_ale_module terminal_recording_module)
target_compile_definitions(terminal_audio_host_tests PRIVATE
    TERMINAL_NATIVE_AUDIO_FAKE_MODULE="$<TARGET_FILE_NAME:terminal_native_audio_fake_module>"
    TERMINAL_LIVE_ALE_MODULE="$<TARGET_FILE:terminal_ale_module>"
    TERMINAL_RECORDING_MODULE="$<TARGET_FILE:terminal_recording_module>")
if(MSVC)
    # Native package validation can point the recorder case at the installed DLL.
    target_compile_definitions(terminal_audio_host_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
set_target_properties(terminal_audio_host_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:terminal_native_audio_fake_module>")

catch_discover_tests(terminal_audio_host_tests TEST_PREFIX "standalone-st07b: "
    DISCOVERY_MODE PRE_TEST
    WORKING_DIRECTORY "$<TARGET_FILE_DIR:terminal_native_audio_fake_module>"
    ADD_TAGS_AS_LABELS
    PROPERTIES ENVIRONMENT "TERMINAL_ST07B_CAPTURE_WAV=${TERMINAL_ST03_ION2G_WAV}" TIMEOUT 20)

# ST07C: the operator's software level, without any device.
add_executable(terminal_software_gain_tests software_gain_tests.cpp audio_recovery_tests.cpp)
target_link_libraries(terminal_software_gain_tests PRIVATE terminal_audio_fanout Catch2::Catch2WithMain)
catch_discover_tests(terminal_software_gain_tests TEST_PREFIX "standalone-st07c: " ADD_TAGS_AS_LABELS)

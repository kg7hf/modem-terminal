# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# Load the scripted provider as a real module; never link its object code.
add_executable(terminal_st06b_tests radio_module_tests.cpp)
target_link_libraries(terminal_st06b_tests PRIVATE ModemTerminal::Framework Catch2::Catch2WithMain)
add_dependencies(terminal_st06b_tests terminal_icom_radio_fake_module)
target_compile_definitions(terminal_st06b_tests PRIVATE
    TERMINAL_ICOM_RADIO_FAKE_MODULE="$<TARGET_FILE_NAME:terminal_icom_radio_fake_module>")
set_target_properties(terminal_st06b_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:terminal_icom_radio_fake_module>")

catch_discover_tests(terminal_st06b_tests TEST_PREFIX "standalone-st06b: "
    TEST_SPEC "[standalone-st06b]"
    DISCOVERY_MODE PRE_TEST
    WORKING_DIRECTORY "$<TARGET_FILE_DIR:terminal_icom_radio_fake_module>"
    ADD_TAGS_AS_LABELS
    PROPERTIES TIMEOUT 30)

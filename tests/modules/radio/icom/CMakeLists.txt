# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

add_library(terminal_icom_radio_fake_module MODULE
    "${PROJECT_SOURCE_DIR}/modules/radio/icom/icom_radio_module.cpp"
    fake_radio_module.cpp)
target_link_libraries(terminal_icom_radio_fake_module PRIVATE terminal_module_contract ModemTerminal::RadioCiv Threads::Threads)
set_target_properties(terminal_icom_radio_fake_module PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/modules/radio/icom"
    LIBRARY_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/modules/radio/icom"
    ARCHIVE_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/modules/radio/icom"
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES)

target_include_directories(terminal_icom_radio_fake_module PRIVATE "${PROJECT_SOURCE_DIR}/modules/radio/icom")

# ST06B product fixture tests: the provider lifecycle driven directly over the
# scripted fake endpoints. The loaded-registry proof over the actual libraries
# is central wiring; no physical device is opened anywhere here.
add_executable(terminal_icom_radio_tests radio_module_tests.cpp "${PROJECT_SOURCE_DIR}/modules/radio/icom/icom_radio_module.cpp")
target_include_directories(terminal_icom_radio_tests PRIVATE ${PROJECT_SOURCE_DIR}/modules/radio/icom)
target_link_libraries(terminal_icom_radio_tests PRIVATE terminal_module_contract ModemTerminal::RadioCiv Threads::Threads Catch2::Catch2WithMain)
add_dependencies(terminal_icom_radio_tests terminal_icom_radio_fake_module)

catch_discover_tests(terminal_icom_radio_tests TEST_PREFIX "standalone-st06b: "
    DISCOVERY_MODE PRE_TEST
    ADD_TAGS_AS_LABELS)

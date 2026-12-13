# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# ST07B Recording fixture tests: the provider lifecycle over an in-memory
# file seam, so header/byte fidelity, exclusive creation, Stop/flush failure
# and the committed count are proven without touching a real disk fault.
add_executable(terminal_recording_tests recording_module_tests.cpp "${PROJECT_SOURCE_DIR}/modules/recording/recording_io.cpp" "${PROJECT_SOURCE_DIR}/modules/recording/recording_module.cpp")
target_include_directories(terminal_recording_tests PRIVATE ${PROJECT_SOURCE_DIR}/modules/recording)
target_link_libraries(terminal_recording_tests PRIVATE terminal_module_contract Modem::Common modem_project_options Catch2::Catch2WithMain)
add_dependencies(terminal_recording_tests terminal_recording_module)
if(MSVC)
    # Keep the checked portable fopen behavior on the shared CRT.
    target_compile_definitions(terminal_recording_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

catch_discover_tests(terminal_recording_tests TEST_PREFIX "standalone-recording: "
    DISCOVERY_MODE PRE_TEST
    ADD_TAGS_AS_LABELS)

# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

add_executable(terminal_file_audio_tests file_audio_provider_tests.cpp)
target_link_libraries(terminal_file_audio_tests PRIVATE terminal_module_contract modem_project_options Catch2::Catch2WithMain)
add_dependencies(terminal_file_audio_tests terminal_file_audio_module)
if(MSVC)
    # These tests use checked portable environment and C file calls.
    target_compile_definitions(terminal_file_audio_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

# The tests load the actual library from the central package directory via its
# generator expression, never a statically linked double. Only the test
# executable's own directory is set here; the module's packaged location is
# central wiring.
set_target_properties(terminal_file_audio_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/ST03B file package")


catch_discover_tests(terminal_file_audio_tests TEST_PREFIX "standalone-st03: "
    DISCOVERY_MODE PRE_TEST
    ADD_TAGS_AS_LABELS
    PROPERTIES ENVIRONMENT "TERMINAL_ST03B_FILE_AUDIO_MODULE=$<TARGET_FILE:terminal_file_audio_module>")

# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# Test-only provider: the same lifecycle code over the deterministic fake
# endpoints, so loaded-DLL tests need no physical device.
add_library(terminal_native_audio_fake_module MODULE
    "${PROJECT_SOURCE_DIR}/modules/audio/native/native_audio_module.cpp"
    fake_audio_provider.cpp)
target_link_libraries(terminal_native_audio_fake_module PRIVATE terminal_module_contract terminal_native_audio_backend ModemTerminal::FileIO ModemTerminal::AleReceive)
if(MSVC)
    target_compile_definitions(terminal_native_audio_fake_module PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
set_target_properties(terminal_native_audio_fake_module PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/modules/audio/native"
    LIBRARY_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/modules/audio/native"
    ARCHIVE_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/modules/audio/native"
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES)

# ST07B fixture tests over the deterministic fake backend. The platform
# backend is only asked device-free questions; no test opens hardware.
add_executable(terminal_native_audio_tests
    capability_filter_tests.cpp
    native_audio_backend_tests.cpp
    native_audio_module_tests.cpp
    native_audio_loaded_tests.cpp
    "${PROJECT_SOURCE_DIR}/modules/audio/native/native_audio_module.cpp")
target_link_libraries(terminal_native_audio_tests PRIVATE terminal_module_contract terminal_native_audio_backend modem_project_options Catch2::Catch2WithMain)
add_dependencies(terminal_native_audio_tests terminal_native_audio_fake_module terminal_native_audio_module)
if(MSVC)
    # The loaded-DLL test reads the module path with checked portable getenv.
    target_compile_definitions(terminal_native_audio_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

# The loaded-DLL proof drives the ACTUAL fake provider library through the
# coordinated factory, never a statically linked double.
catch_discover_tests(terminal_native_audio_tests TEST_PREFIX "standalone-st07b: "
    DISCOVERY_MODE PRE_TEST
    ADD_TAGS_AS_LABELS
    PROPERTIES ENVIRONMENT "TERMINAL_ST07B_NATIVE_AUDIO_FAKE_MODULE=$<TARGET_FILE:terminal_native_audio_fake_module>")

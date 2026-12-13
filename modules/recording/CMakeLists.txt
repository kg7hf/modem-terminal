# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# ST07B Recording: a separate loadable raw-audio recording provider on the
# coordinated module contract. It consumes copied, unchanged blocks from the
# shared Audio source - no second capture, no conversion, no device controls -
# and writes WAV files that preserve samples, rate, valid bits and channels
# exactly. Nothing links its objects; consumers load the library through the
# versioned factory symbol.
add_library(terminal_recording_module MODULE
    recording_io.cpp
    recording_module.cpp
    recording_provider.cpp)
target_link_libraries(terminal_recording_module PRIVATE terminal_module_contract Modem::Common)
if(MSVC)
    # Keep the checked portable fopen behavior on the shared CRT.
    target_compile_definitions(terminal_recording_module PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
set_target_properties(terminal_recording_module PROPERTIES
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES)

if(MODEM_TERMINAL_BUILD_TESTS)
    add_subdirectory("${PROJECT_SOURCE_DIR}/tests/modules/recording" "${CMAKE_CURRENT_BINARY_DIR}/tests")
endif()

# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# ST03B file-audio provider: a real loadable library over the existing strict
# WAV reader, exporting only the coordinated C++ factory. The host loads it by
# absolute path; nothing links its objects.
add_library(terminal_file_audio_module MODULE
    file_audio_provider.cpp
    file_audio_module.cpp)
target_link_libraries(terminal_file_audio_module PRIVATE terminal_module_contract ModemTerminal::FileIO modem_project_options)
set_target_properties(terminal_file_audio_module PROPERTIES
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES)

if(MODEM_TERMINAL_BUILD_TESTS)
    add_subdirectory("${PROJECT_SOURCE_DIR}/tests/modules/audio/file" "${CMAKE_CURRENT_BINARY_DIR}/tests")
endif()

# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# ST07B: the native audio device internals - the exact-format, unchanged-
# source backend behind the coming Audio provider. The provider library and
# its binding to the frozen portable audio contract arrive at contract
# handoff; until then this is the backend seam, the platform implementation
# and the deterministic fake with its fixture tests.
if(WIN32)
    add_library(terminal_native_audio_backend STATIC winmm_audio_backend.cpp winmm_endpoint_probe.cpp)
    # The query-only endpoint capability probe uses Core Audio COM activation.
    target_link_libraries(terminal_native_audio_backend PRIVATE winmm ole32)
else()
    # The ALSA exact-format backend is a follow-up round; until it lands the
    # factory answers unavailable truthfully.
    add_library(terminal_native_audio_backend STATIC audio_backend_unavailable.cpp)
endif()
target_include_directories(terminal_native_audio_backend PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(terminal_native_audio_backend PUBLIC Modem::Common PRIVATE modem_project_options)
# The backend is destined for a loadable provider library.
set_target_properties(terminal_native_audio_backend PROPERTIES POSITION_INDEPENDENT_CODE ON)

# The real loadable provider on the coordinated module contract: the native
# root over the platform backend. Its object code is never linked into a host
# or test executable; consumers load the library through the versioned
# factory symbol. roles() exposes the audio views at the central module revision.
add_library(terminal_native_audio_module MODULE
    native_audio_module.cpp
    native_audio_provider.cpp)
target_link_libraries(terminal_native_audio_module PRIVATE terminal_module_contract terminal_native_audio_backend)
set_target_properties(terminal_native_audio_module PROPERTIES
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN YES)

if(MODEM_TERMINAL_BUILD_TESTS)
    add_subdirectory("${PROJECT_SOURCE_DIR}/tests/modules/audio/native" "${CMAKE_CURRENT_BINARY_DIR}/tests")
endif()

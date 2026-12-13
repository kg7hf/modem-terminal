# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# ST06B: the isolated Icom Radio provider on the coordinated C++ module
# contract. The native library composes the real OS serial port; the fake,
# test-only library runs the same lifecycle code over the agreed deterministic
# scripted endpoints, so loaded-DLL tests need no physical device. Nothing
# links these objects; consumers load the actual library through the
# versioned factory symbol.
# The provider runs its own serial worker thread.
find_package(Threads REQUIRED)

if(TARGET ModemTerminal::RadioNative)
    add_library(terminal_icom_radio_module MODULE
        icom_radio_module.cpp
        native_radio_module.cpp)
    target_link_libraries(terminal_icom_radio_module PRIVATE terminal_module_contract ModemTerminal::RadioNative Threads::Threads)
    set_target_properties(terminal_icom_radio_module PROPERTIES
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN YES)
endif()

if(MODEM_TERMINAL_BUILD_TESTS)
    add_subdirectory("${PROJECT_SOURCE_DIR}/tests/modules/radio/icom" "${CMAKE_CURRENT_BINARY_DIR}/tests")
endif()

# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# The same codec fixtures and wire vectors run in the desktop and portable builds.
function(add_remote_wire_tests options_target)
    add_executable(remote_wire_tests "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/ale1_wire_tests.cpp")
    target_link_libraries(remote_wire_tests PRIVATE ModemTerminal::RemoteWire ${options_target} Catch2::Catch2WithMain)
    catch_discover_tests(remote_wire_tests TEST_PREFIX "remote-serial: "
        DISCOVERY_MODE PRE_TEST
        ADD_TAGS_AS_LABELS)
endfunction()

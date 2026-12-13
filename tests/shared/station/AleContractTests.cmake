# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# The portable station contract tests. The desktop graph and portable/ both
# build this one source, each with its own warning and runtime options.
function(add_ale_contract_tests options_target)
    add_executable(ale_contract_tests "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/ale_contract_tests.cpp")
    target_link_libraries(ale_contract_tests PRIVATE
        ModemTerminal::StationContract ${options_target} Catch2::Catch2WithMain)
    catch_discover_tests(ale_contract_tests TEST_PREFIX "remote-ale-p1: "
        DISCOVERY_MODE PRE_TEST
        ADD_TAGS_AS_LABELS)
endfunction()

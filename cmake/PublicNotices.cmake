# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later
# Preserve the candidate's licence notices in every install. They describe the
# rehearsed Windows SDK; replacement SDKs need their matching notices/source.
install(FILES "${PROJECT_SOURCE_DIR}/COPYING" "${PROJECT_SOURCE_DIR}/THIRD_PARTY.md"
    DESTINATION share/licenses/modem-terminal)
install(DIRECTORY "${PROJECT_SOURCE_DIR}/third_party/"
    DESTINATION share/licenses/modem-terminal/third_party)

if(MODEM_TERMINAL_BUILD_TESTS)
    find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)
    add_test(NAME terminal.public-fixture-installer
        COMMAND "${Python3_EXECUTABLE}" -B "${PROJECT_SOURCE_DIR}/tests/tools/test_install_replay_fixture.py")
endif()

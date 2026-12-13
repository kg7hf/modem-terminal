# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later

# Shared by the standalone framework and the retained legacy suites.
# --- Catch2: the test framework (as in modem-core-full) ---
# Every suite here is Catch2 (the last hand-rolled one, host_session_tests, moved with
# the shared receive rules), and every new test is a Catch2 case. Catch2 is fetched at
# configure time, fixed to one release by commit, and built without exceptions like
# the modem: a failed REQUIRE ends that test's process, and each test case is its own
# CTest test.
include(FetchContent)
set(CATCH_CONFIG_DISABLE_EXCEPTIONS ON CACHE BOOL "Build Catch2 without exceptions, like the modem" FORCE)
FetchContent_Declare(Catch2
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG 317ac1ed4c0bb6e6b91eafc817e05c488feffcb3 # v3.16.0
    SYSTEM)
FetchContent_MakeAvailable(Catch2)
list(APPEND CMAKE_MODULE_PATH ${catch2_SOURCE_DIR}/extras)
include(Catch)

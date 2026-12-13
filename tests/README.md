<!--
Copyright (C) 2026 Paul R. Decker
SPDX-License-Identifier: GPL-3.0-or-later
-->

# Current terminal tests

All active tests and test-only helpers live in this tree. Component directories
mirror production code: apps/terminal, modules, framework, platform, shared,
standalone and support. CMake includes the existing target fragments at their
production setup points; there is no separate root tests build.

Use the [public build/test guide](../docs/build-and-test.md) for full CTest,
portable-only and installed replay checks. Fake providers and test helpers are
not installed into the application. Qt tests use their existing offscreen
settings. Platform-only tests remain conditional on their implementation.

Legacy applications/tests, private CI orchestration and unfinished M110 receive
extraction are outside this source package. The remaining tests preserve their
assertions, identities and runtime logic. MODEM_TERMINAL_BUILD_TESTS=OFF disables
Catch2 and test targets. The Visual Studio loader probe remains a development
tool and is not installed into the release package.

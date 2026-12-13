<!--
Copyright (C) 2026 Paul R. Decker
SPDX-License-Identifier: GPL-3.0-or-later
-->

# Portable codec and desktop build guide

## Choose the build graph explicitly

Run these commands from the terminal checkout. These are CMake configurations,
not named presets: this repository has no CMakePresets.json. Use separate build
directories for different graphs, compilers or runtimes.

| Graph | Selection | Dependencies |
| --- | --- | --- |
| Portable contract + ALE1 codec | `cmake -S portable -B build/portable` | C++23; Catch2 only when tests are enabled. No core, radio package, Qt, native driver or desktop toolchain lock. |
| Portable station engine too | Add `-DMODEM_TERMINAL_PORTABLE_ENGINE=ON -DCMAKE_PREFIX_PATH=<core-prefix>` | Installed ModemCore Common/M141 built for this compiler/target. |
| Standalone Qt terminal | Root configure with `-DMODEM_TERMINAL_BUILD_LEGACY=OFF -DMODEM_TERMINAL_BUILD_OPERATOR=ON` | Pinned installed ModemCore and RadioControl, matching shared Qt. |
| Empty Qt shell | Root configure with `-DMODEM_TERMINAL_BUILD_LEGACY=OFF -DMODEM_TERMINAL_BUILD_SHELL_ONLY=ON` | Shared Qt and qualified desktop compiler; no ModemCore or RadioControl discovery. |

`MODEM_TERMINAL_BUILD_NETWORK=ON` adds the HTTP provider; Linux requires libcurl
headers/libraries. It does not enable reporting or make network requests by itself.
The production remote serial backend is currently Windows-only. Portable codec
and client logic do not establish a working Linux/macOS serial backend.

## Build the portable slice

```sh
cmake -S portable -B build/portable -DCMAKE_BUILD_TYPE=Release
cmake --build build/portable --config Release --parallel 2
ctest --test-dir build/portable -C Release --no-tests=error --output-on-failure
```

Tests reuse the existing station-contract cases and ALE1 wire-vector/parser cases.
`MODEM_TERMINAL_PORTABLE_BUILD_TESTS=OFF` removes Catch2 and host tests; the codec
and independent public-header compile checks still build. Run the registered tests with CTest as above. Engine testing can be
omitted separately with `MODEM_TERMINAL_PORTABLE_ENGINE_TESTS=OFF` when linking
for a cross target. Do not run target binaries as host tests.

## Include the codec in another CMake application

```cmake
# terminal_source is this checkout, pinned by the consuming project.
# firmware_options is the consumer's existing warnings/runtime options target.
set(MODEM_REMOTE_WIRE_OPTIONS_TARGET firmware_options)
include("${terminal_source}/shared/remote_modem/remote_wire.cmake")
target_link_libraries(my_endpoint PRIVATE ModemTerminal::RemoteWire)
```

`remote_wire.cmake` creates the static `modem_remote_wire` target and alias
`ModemTerminal::RemoteWire`, including `ModemTerminal::StationContract` if needed.
All source/header paths are relative to the included file, not the consumer's
project root. C++23 and the contract's include path propagate to consumers.
`MODEM_REMOTE_WIRE_OPTIONS_TARGET` is optional and applies privately to codec
compilation; the caller must provide a real options target before inclusion.
The desktop selects `modem_project_options`; portable/ selects
`modem_portable_options`. The first inclusion defines the target; later includes
do not replace its options. Use a separate build graph for a different toolchain.

The shared codec, station-engine and ALE-core includes leave position-independent
code to the consumer through CMake's `CMAKE_POSITION_INDEPENDENT_CODE` setting.
They do not force `-fPIC` on firmware. The desktop wrappers explicitly enable PIC
for these archives because they feed shared provider libraries.

This includes framing, bounded parsing and station payload serialization. It
provides no USB driver, task, endpoint dispatcher, reconnect policy or station
engine. The application supplies those. The codec uses the fixed-width representation documented below.
The existing public codec API remains documented in the
[wire specification](ale1-wire.md).


For desktop dependencies and coordinated toolchains, use the [build guide](../build-and-test.md) and [Visual Studio guide](../visual-studio.md).

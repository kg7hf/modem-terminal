<!--
Copyright (C) 2026 Paul R. Decker
SPDX-License-Identifier: GPL-3.0-or-later
-->

# Visual Studio 2022 development workspace

The generated solution has the terminal EXE, replay CLI, each delivered provider
DLL, shared framework and test projects. CMake is the source of the project
graph; do not maintain separate hand-edited `.vcxproj` files.

Use Visual Studio 2022 x64, toolset 14.44.35207 (compiler 19.44.35215), Windows
SDK 10.0.26100.0, CMake 3.25+, and shared Qt 6.8.3 msvc2022_64 with Debug DLLs.
The helper consumes installed public ModemCore and RadioControl packages. Each
must contain distinct Debug and Release libraries, built with `/MDd` and `/MD`.
It rejects imported-configuration fallback to Release when Debug is selected.

## Prepare dependencies once

In a Visual Studio developer PowerShell, use the following for the public core;
repeat for the public radio with `-DRADIO_CONTROL_BUILD_TESTS=OFF` instead of
`-DMODEM_BUILD_TESTS=OFF` and its own source/build/install paths:

```powershell
cmake -S CORE_SOURCE -B build/core-vs -G 'Visual Studio 17 2022' -A x64 -T 'v143,version=14.44.35207' '-DCMAKE_CONFIGURATION_TYPES=Debug;Release' '-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded$<$<CONFIG:Debug>:Debug>DLL' -DCMAKE_SYSTEM_VERSION=10.0.26100.0 -DCMAKE_DEBUG_POSTFIX=d -DMODEM_BUILD_TESTS=OFF -DCMAKE_INSTALL_PREFIX=CORE_PREFIX
cmake --build build/core-vs --config Debug --parallel 2
cmake --install build/core-vs --config Debug
cmake --build build/core-vs --config Release --parallel 2
cmake --install build/core-vs --config Release
```

The `d` postfix prevents installing Release over Debug. A previously qualified
Release prefix may be reused if its exact source/toolchain matches; copy or
install into a separate combined development prefix rather than modifying an
active release package.

## Generate the solution

```powershell
.\tools\configure_visual_studio.ps1 -CorePrefix CORE_PREFIX -RadioPrefix RADIO_PREFIX -QtPrefix QT_PREFIX
```

Open `build/vs2022/ModemTerminal.sln`, select Debug or Release and build
`modem_terminal`. It stages matching Qt/runtime DLLs and all provider projects:
file audio, native audio, ALE waveform, Icom radio, recording, logging, network,
local ALE station and embedded ALE station. F5 starts the operator in that
configuration's `bin` directory. Hardware connection remains an operator action.

| Parameter | Meaning |
|---|---|
| `CorePrefix`, `RadioPrefix`, `QtPrefix` | Required existing installed dependency roots; no source checkout is fetched or switched |
| `BuildRoot` | Optional generated solution/build folder; default `build/vs2022` |
| `VisualStudioInstance` | Optional installed VS instance path |
| `Tests` | Register tests in the development solution; requires `ReplayWav` |
| `ReplayWav` | Existing independent ION2G WAV file, passed to ST03 test configuration |
| `Catch2Source` | Optional existing pinned Catch2 source; otherwise CMake fetches it when tests are enabled |
| `Build` | Build both configurations with two workers and run the offline provider/dependency probe |

Debug and Release output folders are separate. The offline probe checks that
providers resolve within the selected package and reject mismatched components.
Debug CRT files are solely for local development and must not be redistributed.
For a release, use `cmake --install BUILD --config Release --prefix PACKAGE`,
then run the [installed-package check](build-and-test.md#verify-the-installed-windows-package).
Installation of the development workspace in Debug is deliberately rejected.

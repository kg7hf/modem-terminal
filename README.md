<!--
Copyright (C) 2026 Paul R. Decker
SPDX-License-Identifier: GPL-3.0-or-later
-->

# Modem Terminal: 2G ALE

The Qt operator runs the station locally on Windows or controls an embedded
modem over its serial data/control link. Audio and radio control stay on
the board in embedded mode. Reception history and HFLINK reporting stay on
the PC. The executable, settings and provider interfaces retain their
existing identities.

This package includes the current operator, headless replay, providers,
shared framework and portable station/wire targets. Legacy applications,
the synthetic developer API fixture and unfinished M110 terminal receive
integration are not included. The separate public modem core retains its
existing M110 serial-tone scope.

Windows supports live native audio, Icom radio control and the embedded
serial provider. Linux supports the Qt/file-replay graph and portable
component tests; its live audio and embedded serial providers are not
implemented. A Linux build is not a claim of those device capabilities.

Use separately prepared public ModemCore and RadioControl installed
packages, with the same compiler, architecture and runtime as the terminal.
There is no private-repository fallback. The [build guide](docs/build-and-test.md)
provides public clone URLs and exact core/radio revisions; install those packages
before configuring the terminal. Do not substitute private Git SHAs or an
unqualified default branch.

Build the operator with CMake, a matching shared Qt SDK and the independent
ION2G fixture package's `m141-ion2g-call-v1/ion2g-call.wav`:

```sh
cmake -S . -B build/release -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="CORE_PREFIX;RADIO_PREFIX;QT_PREFIX" -DTERMINAL_ST03_ION2G_WAV=FIXTURE_PATH/ion2g-call.wav
cmake --build build/release --parallel 2
ctest --test-dir build/release --output-on-failure --no-tests=error
cmake --install build/release --prefix package
```

Windows requires MSVC19.44.35215 (/MD), Qt6.8.3 msvc2022_64. Linux requires
GCC14.2.0 and shared Qt6.4 or newer; the Reporting provider requires libcurl.
Use an x64 Visual Studio developer shell for the Windows build.

Owned source and documentation are Copyright (C) 2026 Paul R. Decker,
GPL-3.0-or-later; see COPYING. Qt, system libraries and the fetched Catch2
retain their own terms. See the [operator guide](docs/operator.md),
[build/test guide](docs/build-and-test.md), [API references](docs/README.md)
and [redistribution terms](THIRD_PARTY.md).

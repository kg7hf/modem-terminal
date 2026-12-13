<!--
Copyright (C) 2026 Paul R. Decker
SPDX-License-Identifier: GPL-3.0-or-later
-->

# Headless replay through loadable providers

ST03B loads `terminal.audio.file` and `terminal.waveform.ale` as separate libraries.
The host links the framework registry, not either provider implementation. It
reuses the strict WAV reader and existing ALE receive service/decoder. This
headless executable is separate from the empty Qt shell; ST04B connects the
operator screen later. No native radio, sound card or reporting connection is
opened by replay.

## Build

Use a compatible installed ModemCore 0.3.x package containing Common and M141, using the
[coordinated toolchain](../../docs/build-and-test.md). Build its static libraries with `-DCMAKE_POSITION_INDEPENDENT_CODE=ON`
for ELF module linking. Qt is not required. From the terminal repository:

```powershell
# $corePrefix is your compatible installed core. $ion2gWav is an absolute path.
cmake -S . -B build/standalone-st03 -G Ninja -DCMAKE_BUILD_TYPE=Release -DMODEM_TERMINAL_BUILD_LEGACY=OFF "-DCMAKE_PREFIX_PATH=$corePrefix" "-DTERMINAL_ST03_ION2G_WAV=$ion2gWav"
cmake --build build/standalone-st03 --parallel 4 --target modem_terminal_replay terminal_st03_tests terminal_file_audio_tests terminal_ale_provider_tests
ctest --test-dir build/standalone-st03 --output-on-failure --no-tests=error -L standalone-st03
```

The independent gate requires the retained ION2G KG7HF-to-ABC recording:
mono PCM16, 48 kHz, 912000 frames. It expects one call at sample 899712 and no
dropped observations. Missing input fails explicitly. The existing core fixture
can be wrapped without changing samples:

```powershell
python .github/scripts/prepare_ale_replay.py $coreSource build/st03-fixture
$ion2gWav = (Resolve-Path build/st03-fixture/ion2g-call.wav).Path
```

That command uses `tests/data/m141/ion2g-call-kg7hf/` in the selected core source
checkout. CI uses the same fixture at `.github/core-ref`, copies its provenance
README, and keeps the input and outputs local to the job. No new fixture is
committed or uploaded as an Actions artifact.

## Run

Use the executable and both provider libraries from `ST03 package` in the build
directory. For a single-configuration Windows build:

```powershell
$package = (Resolve-Path 'build/standalone-st03/ST03 package').Path
& "$package/modem_terminal_replay.exe" $package $ion2gWav ABC 28312500 --expect-call KG7HF ABC
```

On Linux use `modem_terminal_replay` without `.exe`. Use the pinned compiler
and a single-config Release build. `cmake --install` stages the executable,
both providers and the Windows shared MSVC runtime together under `bin/`.
Keep that generated package together. The CLI reports actual loaded library
paths on stderr and copied decoded observations plus the terminal outcome as
JSON lines on stdout. The optional frequency is declared recording metadata,
not a radio readback or an RF measurement.

Exit 0 requires clean nonempty EOF and zero dropped observations. With
`--expect-call`, exactly one decoded call must match the supplied addresses.
A wrong expectation, bad/missing input, missing/incompatible provider or failed
cleanup exits nonzero. Usage errors exit 2. Required tests exercise Pause,
backpressure, cancellation without EOF flush, checked reverse cleanup and a
fresh session; no plugin is restarted in place.

See the [frozen contract](../../docs/reference/providers.md)
for typed records and lifecycle rules. macOS portability is not a native Mac
qualification claim; consult the packet receipt for executed platform evidence.

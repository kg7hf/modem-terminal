<!--
Copyright (C) 2026 Paul R. Decker
SPDX-License-Identifier: GPL-3.0-or-later
-->

# Current native helpers

These files have current standalone consumers:

| Sources | Consumers |
| --- | --- |
| `file_io.*` | Audio settings, file-audio provider, ALE replay/profile/report services and tests |
| `native_serial_port.*` | Shared CI-V transport used by the Icom radio provider |
| `capture_timeline.hpp` | Shared ALE live input |

`platform/CMakeLists.txt` builds the independent file/serial targets. Legacy
applications also use these same implementations.

Legacy-only native audio, FUNcube DSP/HID/capture, UDP transport, DTE/discovery
services and board/runtime facade now live in `legacy/platform/`.
The FUNcube demodulator remains functional 192 kHz I/Q to 48 kHz USB DSP, with
its tests under `legacy/tests/`. The current native-audio provider does not
consume that path. Future reuse starts by extracting it from `legacy/`.

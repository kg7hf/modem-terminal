<!--
Copyright (C) 2026 Paul R. Decker
SPDX-License-Identifier: GPL-3.0-or-later
-->

# Terminal documentation

Start with the [operator guide](operator.md) to select a local or embedded station.
Use [build, test and install](build-and-test.md) for the supported desktop and
portable configurations, or the [Visual Studio guide](visual-studio.md) for debugging.

The developer references explain ownership, return values, error handling and
examples alongside the maintained headers and tests:

- [Station architecture and session API](architecture/station.md): one UI,
  local and embedded providers, borrowed services and checked shutdown.
- [Module, replay, audio and radio APIs](reference/providers.md): coordinated
  module ABI, lifecycle, asynchronous device operations and sample ownership.
- [ALE commands and embedded radio configuration](reference/station-commands.md):
  call/message admission, TX permission, radio catalog and bounded readback.
- [ALE1 wire reference](reference/ale1-wire.md): framing, session records,
  settings, events, version negotiation and worked byte vectors.
- [Serial backend and saved preferences](reference/serial-backend.md): request
  deadlines, controller loss, cleanup before disconnect and failed saves.
- [Remote serial control](reference/remote-serial-control.md): DTR/RTS reset
  ordering, Windows errors, UART/CDC boundaries and software tests.
- [Portable codec integration](reference/portable-build.md): Qt-free targets and
  how another CMake application includes the codec.

The [tests guide](../tests/README.md) maps the source test tree to these components.
Software checks do not substitute for radio, USB, audio or board acceptance.
The [redistribution guide](../THIRD_PARTY.md) covers bundled dependency terms.

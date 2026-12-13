<!--
Copyright (C) 2026 Paul R. Decker
SPDX-License-Identifier: GPL-3.0-or-later
-->

# Windows package

Install the complete Release package as described in the [build guide](build-and-test.md).
Keep its executable, provider DLLs, runtime DLLs, platform plugin and notices together.
Use the [operator guide](operator.md) to select the station.

## Standalone embedded ALE connection

For the standalone ALE operator, choose the board's COM port on **Modem**.
The SK-AM64 uses the CP2105 **Enhanced** UART on J11 at 115200 8N1; COM15 is a
bench example only. Use the port actually enumerated on your PC. This is the
modem control connection, separate from the radio CAT connection.

The terminal opens with DTR and RTS low, lowers both again for synchronization,
waits 100 ms, purges RX/TX, then raises both before the TransportReady/Hello
exchange. RTS mirrors DTR because this UART carries no DTR wire; CDC stations
ignore RTS. Hardware flow control remains off. Neither signal means radio PTT,
station start/stop, or processor reset. A failed line transition or purge is a
connection error, not a successful reset. Closing adds no explicit toggle;
port-driver close behavior and firmware controller-loss handling still apply.
See [remote serial control](reference/remote-serial-control.md) for the API and
software test boundary. On 2026-12-12, the firmware SME replayed this exact Win32
call sequence through ctypes on the SK-AM64's CP2105 Enhanced port (COM15 on that
bench PC). Two resets produced TransportReady epochs 1 and 2, and their Hello
exchanges completed successfully as sessions 1 and 2. This checks the line
sequence against the real SK firmware; it does not validate this PR's compiled
modem-terminal binary. A DK1/EVK CDC board was not tested.

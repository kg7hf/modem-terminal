<!-- Copyright (C) 2026 Paul R. Decker (KG7HF)
SPDX-License-Identifier: GPL-3.0-or-later -->
# Remote ALE serial control

The embedded station provider owns one exclusive Windows COM port. The PC must
clear stale bytes before Hello. It lowers both DTR and RTS, waits 100 ms, purges
both directions, then raises both. A USB CDC station uses DTR and ignores RTS;
a UART station without DTR can use RTS as its transport-reset signal.

On SK-AM64, the CP2105 Enhanced UART routes PC RTS to the SoC CTS input. COM15
is one bench PC's port number; the operator selects the actual enumerated port.
The PC uses 115200 8N1 and disables hardware flow control. RTS is manually driven,
not a flow-control handshake. Neither DTR nor RTS means PTT, station start/stop,
or processor reset. Firmware may apply its configured controller-loss policy
when a transport session ends.

## `WinSerialPort::reset()`

**Header:** `modules/station/ale_remote/serial_port_win.hpp`.
**Return:** `true` only if every required control and purge call succeeded.
On `false`, `error()` describes the failed operation and Windows error number.

**Precondition:** `open(port)` succeeded, and the provider owns this port on its
worker. A closed port fails without making a platform call.

**Sequence:** `CLRDTR`, `CLRRTS`, `Sleep(100)`, purge RX/TX clear and abort flags,
`SETDTR`, `SETRTS`. Both low operations precede settling; both high operations
follow the purge. No protocol bytes are sent by this method. The existing
client starts TransportReady/Hello only after a successful return.

**Failure:** stop at the first failed operation. A partially changed line state
is not reported as a completed reset. The owner follows its existing failure
and close path; this method adds no retry or compensating toggle. `close()`
closes the handle without an explicit DTR/RTS change. The Windows driver may
change electrical line state when it closes the port.

```cpp
// Called by the provider's worker, after checked open of the selected COM port.
if (!port.reset())
{
    report_connection_error(port.error()); // Application's diagnostic sink.
    port.close();
    return;
}
// Wait for TransportReady before sending Hello; do not transmit station commands.
```

## Platform-call seam

`WinSerialPort()` uses the actual Win32 functions. The internal overload
`explicit WinSerialPort(WinSerialApi api) noexcept` copies a complete function
pointer table. Every entry must be valid; table callbacks must obey the Win32
signatures and their state must outlive the port. This is an internal test seam,
not a provider ABI or an alternative serial protocol. Construction opens nothing;
the destructor closes an owned handle.

The Windows-only `remote_serial_port_tests` target substitutes platform calls
while compiling the production `serial_port_win.cpp`. It checks configured line
levels and flow control, the reset sequence, each control/purge failure and
closed-port handling. Run the cases with:

```text
cmake --build BUILD --config Release --target remote_serial_port_tests --parallel 2
ctest --test-dir BUILD -C Release -R "^remote-serial: Windows modem reset" --output-on-failure --no-tests=error
```

These are software tests without hardware. SK-AM64 session establishment and
DK1/EVK CDC regression remain board checks; no RF or transmitter operation is
needed to check the handshake. The separate `platform/native_serial_port.cpp`
serves radio CI-V and is not used by the remote ALE provider.

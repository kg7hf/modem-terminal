<!--
Copyright (C) 2026 Paul R. Decker
SPDX-License-Identifier: GPL-3.0-or-later
-->

# Serial backend and saved preferences

The Windows serial provider implements the shared station interface. The board owns audio, radio and station execution; the PC owns presentation, history and reporting.

## Connect and reset

The Windows provider opens with DTR and RTS low at 115200 8N1, without hardware
flow control. Reset lowers DTR then RTS, waits 100 ms, purges both directions,
then raises DTR followed by RTS. A failed control or purge call fails reset;
the client closes the port and sends no Hello. CDC uses DTR and ignores RTS;
a UART station without DTR can use RTS as its reset signal. CDC acknowledges
the low reset boundary; UART has no such acknowledgement and uses the fixed
settle followed by the TransportReady/Hello epoch check. Neither line means PTT
or processor reset. See [remote serial control](remote-serial-control.md) for
the API, Windows call sequence, error handling and software tests.

## Request completion and detach

Session termination invokes the modem's controller-loss handling. Under policy 3 this stops receive, scan and link activity and holds TX until explicit resume. An individual request timeout therefore retires the request without closing the session. Hardware behavior still requires verification with the selected firmware and board.

### Request deadlines and usage

The owner calls service() regularly. Each staged read/command has 5 seconds for
its initial response, including time spent sending. The first accepted command
result starts a separate 180-second completion budget; repeated acceptance cannot
extend it. This is one completion budget for the current operations; the client
does not infer a longer budget from progress or repeated acceptance.

service() consumes incoming results before evaluating deadlines, so a final
result available on the deadline turn wins. Expiration retires only that request.
A submitted command yields a provider-origin unknown outcome and is never resent.
Its late result is ignored by request ID; subsequent commands remain possible.
The endpoint may still be performing the operation and may return busy to another
request. The UI must not infer that unknown means cancelled or safe to repeat.
Snapshots expose pending embedded operations for reconciliation.

For an internal snapshot/event/time read, retire the timed-out request and wait
30 seconds before the next read of that kind. A timed-out snapshot is marked stale
and the next poll requests a full copy; UTC timeout clears synchronized status.
Heartbeats continue at the existing cadence. This avoids immediate retries or
catch-up bursts. Successful background polling cadence is unchanged. Transport,
framing, handshake and heartbeat failures retain their existing connection-loss
handling; only an individual response/completion timeout becomes nonfatal.

Example: Enable Receive is sent but its reply is lost. The caller receives unknown,
not failed or cancelled; the session and scan remain connected. A late reply has
no second outcome. Read current station state before deciding whether to issue a
new operator command.

### Bounded cleanup before disconnect

request_detach() closes new command admission and rejects ordinary unsent work
as rejected/stale. It retains queued StopAle and SetTransmitEnabled(false), sends
them at frame boundaries, and waits for their terminal results. Heartbeats remain
serviced during this wait. Already outstanding cleanup participates in the same
wait. The cleanup budget is one second from the detach request and repeated
Detach calls do not extend it.

When cleanup completes or that budget expires, send Detach. Unsent cleanup at the
bound is rejected explicitly; sent but unanswered work is unknown when the
connection ends. No command is retransmitted. The existing 250 ms Detach flush
budget remains; if blocked transmission prevents even staging Detach, the total
fallback bound is one second plus 750 ms, evaluated by the regular owner service.
A closed port is not proof that cleanup executed. Under loss policy 1 the station
can continue, so the caller must retain an unknown cleanup outcome honestly.

Example: Disable TX followed immediately by Disconnect sends Disable TX before
Detach and waits briefly for its result, rather than dropping the queued disable.
The one-second local wait bounds cleanup without claiming that a closed port confirms the operation.

### Explanation and validation

A heartbeat means the modem is alive, not that every command completed. Stop
waiting for one lost answer without hanging up on a working station. When the
operator does hang up, first give queued stop/disable instructions a bounded
chance to arrive and finish.

The client tests cover deadlines, repeated acceptance, late-result suppression, bounded cleanup and heartbeat failure.


## Bounded serial work and PC preference storage

Serial service and preference storage preserve the ALE1 message format and the station scheduling policy. They do not retry commands.

### Serial service contract and use

`RemoteClient::service()` makes at most one `SerialTransport::write()` call per
turn. A positive partial write advances the current frame offset; a zero-byte
write leaves it unchanged. The next regular owner turn reads input and checks
existing deadlines before continuing the exact unsent suffix. New frames still
wait for the current frame boundary, with cleanup retaining its existing priority.

The owner must keep calling `service()` at its existing cadence; it must not add
a tight retry loop to flush a frame. Example: if the transport accepts three bytes,
return to the owner after those three bytes and send the remainder on later turns.
The receiver reconstructs one frame and executes its command once.

This is a bound on write calls per turn, not a hard wall-clock guarantee. The
Windows synchronous adapter retains its 100 ms configured write timeout and its
100 ms reset settling delay. Driver and OS scheduling still determine elapsed
time. The provider does not implement overlapped I/O or claim measured hardware
latency. The heartbeat liveness window is measured from the last completed Hello or
heartbeat reply, even if a blocked outgoing frame prevents staging a new heartbeat.
After more than three seconds without that confirmation, normal owner servicing
fails the connection, closes the port, and settles handed-on commands as unknown.
Receiving a valid heartbeat reply in the deadline turn still wins because input
is processed first. Other traffic does not renew this window. The liveness check also covers a blocked non-heartbeat frame; individual-request timeouts remain nonfatal to the session.

### Backend settings API and operator behavior

`load_modem_backend(path)` reads at most 512 bytes plus the shared reader's single
byte overflow probe. Empty paths and missing files return the default local choice
without an error. Inspection errors, failed reads, oversized files and parse errors
return the local default with a nonempty `ModemBackendLoad::error`. Oversize input
is distinguished from an ordinary read failure so permissions or a locked file
are not misreported as a size problem. The application
loads once at startup and passes that same result into `OperatorProviders` so the
controller displays the error associated with the selected fallback.

`save_modem_backend(path, settings)` returns an empty string on success and an
error on invalid input or filesystem failure. It reuses `write_text_file_atomic`,
which creates an exclusive temporary file in the destination directory and checks
replacement. It does not delete the previous destination to make replacement work.
The selected filesystem must support the helper's replacement operation; this is
not a guarantee of durability across power failure.

`OperatorController::remember_modem_backend(settings)` publishes a new saved choice
only after a successful save. On failure it retains the previous choice and exposes
`ModemPanelSnapshot::settings_error`; success clears the warning. The Modem tab
renders this PC persistence warning independently of modem connection diagnostics.

Usage: selecting Embedded modem calls `remember_modem_backend` before requesting a
switch. If saving fails, the selector returns to its last saved value, displays the
error and does not switch. Connecting to a typed port is still permitted if that
port cannot be remembered: the current connection uses its copied port, and the
tab says that the port was not saved for next time. It must not claim that a failed
save changed the startup configuration.

Plain-language explanation: send one piece, then give the rest of the PC work a
turn. Keep the old preference file until the replacement succeeds, and tell the
operator when the choice could not be remembered.

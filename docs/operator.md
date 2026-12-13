<!--
Copyright (C) 2026 Paul R. Decker
SPDX-License-Identifier: GPL-3.0-or-later
-->

# Operate a native or embedded ALE station

The ALE page is the shared operating view. The Modem page chooses where the
station runs. That choice determines which device settings apply; it does not
move reception history or HFLINK reporting away from the PC.

## Choose the station

On Windows, open **Modem** and select either the local PC station or an embedded
modem on a COM port. Connect only the intended device. The embedded backend is
a data/control interface: the board owns its audio, radio, scan and automatic
response work. Its radio model and serial settings are configured through the
embedded radio controls, using the capabilities reported by that firmware.
A Digirig audio device is not a radio-protocol identity. Choose the actual radio
model supported by the firmware; an unsupported model is not auto-detected.

For a local station, choose the Windows audio input/output and Icom radio
provider and connection settings. The Radio and Audio views show their own
setup controls. These PC devices are not required by an embedded station.
Linux can display/replay and test the portable code, but this release does not
supply Linux live audio or a Linux embedded serial provider.

## Connect and reconcile settings

The embedded COM list refreshes on entry and retains the saved selection when
available. Connect opens the transport, performs Hello, synchronizes UTC and
reads station state/settings. Read the displayed identity before applying
settings. A matching profile means the compared settings match; it is not a
claim that receive is running or that a radio is connected.

The Windows transport uses 115200 8N1 with no hardware flow control. It mirrors
DTR on RTS during transport reset, allowing a UART board without a DTR wire to
use RTS instead; USB CDC boards ignore RTS. For the SK-AM64, select the CP2105
Enhanced port (COM15 on one bench PC, not a fixed port). Neither line keys the
radio or resets its processor. See [remote serial control](reference/remote-serial-control.md).

If the board reports a controller-loss hold, use **Resume after connection
loss**. This is separate from Resume scan: it clears the loss hold under the
board's selected policy. Reconnection does not silently clear an operator's
hold. The firmware may continue independently, hold TX, or stop ALE according
to its configured three-way controller-loss policy. Select that behavior in
setup; closing the UI does not always mean the radio station stops.

Settings can be checked, applied and saved on supported firmware. Applying
changes active settings; saving makes them durable. Read the result and active
versus saved state. A failed operation is not displayed as a successful save.
For the detailed radio settings and field meanings, see
[embedded radio setup](reference/station-commands.md#embedded-radio-setup) and the
[radio profile reference](reference/providers.md#radio-asynchronous-operations-and-checked-retirement).

## Receive, scan and call

Enable ALE receive, then start Scan over the selected channel group. Hold
pauses on a channel; Resume continues scanning; Stop scan leaves receive on the
last channel where supported. A call can use a confirmed stopped channel; it
does not require scanning. A permitted channel, usable station, valid peer and
TX permission are still required. Read the adjacent reason if a control is
unavailable rather than repeatedly sending commands.

**Enable TX** is a station-wide permission, remembered by the station/settings
path. Permission alone does not key the radio. Automatic responses also depend
on answer policy; automatic soundings depend on their schedule and readiness.
An embedded board applies its own station rules even when the PC disconnects.

Use the peer address field or a heard-traffic entry for a call. A directed LQA
exchange exchanges measurements and automatically unlinks when complete in the
shared station logic. Inactivity timeout is separately configurable, default
30 seconds, for links that do not receive further activity. It is not proof the
peer received termination. Message calls and directed LQA have distinct
admission rules; the UI explains combinations the core does not support.

## History, recording and reporting

Heard traffic contains live observations and separately labelled restored
history. Restored history is not automatically uploaded as new reception.
The PC owns the history file and HFLINK queue for both station locations.
Configure identity/reporting permission and inspect the Reporting view's
status and rejection reason. A decoded row, saved record or queued request is
not confirmation that a remote reporting service accepted it.

The Recording and Logging views configure PC-side data capture and diagnostics.
They do not imply that embedded audio is streamed over the command transport.
For exact event fields, ordering, retained state and loss handling, see
[station session](architecture/station.md),
[serial backend](reference/serial-backend.md) and
[heard traffic history](reference/station-commands.md#call-with-message).

## Diagnose a startup problem

First read the Modem identity/status, then receive state, controller-loss hold,
confirmed channel and TX readiness. A connected COM port is only the transport.
If no new receptions appear, distinguish live traffic from restored history
before diagnosing reporting. For native stations, check audio route and radio
readback; for embedded stations inspect the board's reported state rather than
changing unused PC audio settings. Keep error messages visible when reporting
a problem, including whether the backend is local or embedded.

## Historical layout illustrations

These [operator/settings layout](design/images/ale-operator-settings.png) and
[open settings layout](design/images/ale-settings-open.png) images are design
mockups, not captures of the current application or evidence of radio operation.
Labels and placement can differ from the installed version; use the instructions
above for current local and embedded setup.

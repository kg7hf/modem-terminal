<!--
Copyright (C) 2026 Paul R. Decker
SPDX-License-Identifier: GPL-3.0-or-later
-->

# ALE commands and embedded radio configuration

## One command path for both station locations

The ALE page uses the shared `AleStationProvider` contract in
[ale_station.hpp](../../include/terminal/ale_station.hpp) and typed records in
[ale_contract.hpp](../../shared/station/ale_contract.hpp). The local provider
executes the shared station engine; the remote provider serializes the same
requests to the board. `StationRuntime` maps results and snapshots for the UI.
History, reception logs and HFLINK reporting remain PC services.

An admitted request is not a successful RF operation. Preserve its identity and
report its terminal result. An unknown outcome means the operation may have run;
do not automatically repeat a call, sounding, settings write or TX-permission
change. The [serial reference](serial-backend.md) explains timeouts and cleanup.

## Call with message

`AleLinkController::call_with_message(peer, text, now_ms) noexcept` returns
`modem::common::Status`. `peer` and `text` are string views borrowed for the call;
the host command path copies admitted values into its bounded worker queue.
The worker revalidates session scope, station state and TX eligibility before
performing the action. A view must not invoke the core FSM or a provider directly.

AMD text is 1 through 90 ASCII characters in the supported range `0x20..0x5F`.
Reject invalid text before output; do not silently convert case, truncate or
replace characters. A directed-LQA request cannot be combined with the same AMD
call. Keep the draft on refusal or timeout so the operator can decide what to do.
A completed handshake is not a remote read receipt.

For example, enter an individual peer and `TEST MESSAGE`, clear directed LQA,
and use **Call with message** when the current action snapshot permits it.
Do not start scanning just to make a fixed-channel call: a call can use the
confirmed, permitted current channel when its normal radio/audio/TX gates pass.
Actual radio operation requires the operator's station setup and authorization.

Received message identity includes session, observation sequence and command
index. Repeated snapshots must not duplicate a message. Keep live versus restored
history explicit; saved history must not become a new HFLINK reception.

## Link inactivity and controller loss

The default link inactivity timeout is 30 seconds. Schema 2 supports 0 (disabled)
or 1 through 3,600 seconds. Firmware/session versions without this feature expose
their capability limitation instead of accepting an unsupported value. The shared
core owns the timer. Currently ALE frames renew activity; voice or front-panel
PTT is not observed by the terminal and cannot implicitly renew it.

Controller loss is separate from link inactivity. The board's selected loss
policy decides whether it continues, holds or stops when the UI disconnects.
Reconnecting alone does not authorize a held station to resume. Use the explicit
resume action when requested, then inspect receive, scanning and TX state.

## Embedded radio setup

The Radio tab follows the station that is actually running. For an embedded
station it displays the board's `RadioInfo`: offered catalog, saved `RadioSetup`
and current `RadioBinding`. The PC's Audio and Radio provider settings do not
configure the board. A DigiRig or USB serial adapter does not identify the radio
protocol attached to it.

`ReadRadio` (operation `0x0040`) has an empty payload and returns `RadioInfo`.
`ApplyRadio` (`0x0041`) sends the current station scope and a `RadioSetup`; unused
scope fields are zero. These require ALE1 minor version 1 or later and the peer's
advertised operation. The terminal uses catalog choices for model, protocol,
PTT, audio path, baud, stop bits and CI-V address. Unknown numeric values are
shown honestly rather than guessed. A saved model outside the catalog cannot be
applied as though it were supported.

| API | Use and result |
|---|---|
| `ModemRadioSession::observe(link, now_ms)` | Advances the portable state machine and returns at most one step. The caller reports `sent()` or `not_sent()`; the session itself performs no I/O. |
| `refresh()` | Requests a bounded refresh, coalescing with existing work. |
| `apply(setup, edit_scope)` | Validates current binding, capability, retained records, availability and edit scope; returns an empty result or a refusal. Stale drafts cannot mutate a replacement session. |
| `result()` / `config_changed()` | Deliver the provider result or current-session change indication so the session can update records and schedule readback. See exact argument types in [modem_radio_session.hpp](../../apps/terminal/modem_radio_session.hpp). |

Apply is available only when the board reports it can accept the change; stop
receive/scan/transmission first when the board requires that. Completion means
saved and handed to the radio service. Only `RadioBinding` describes what is in
use, and it carries no applied-setup revision. Therefore a same-model old binding
cannot prove that a new Apply has taken effect.

After Apply, the terminal performs a readback and four bounded follow-up reads
at 1, 3, 7 and 15 seconds, without stopping early on a plausible old binding.
One request is outstanding at a time. New binding/epoch, current-session
configuration events, explicit Refresh and opening the page can request another
read. There is no continuous radio polling at rest. After the follow-up window,
a later change becomes visible on the next such trigger.

Example: with an embedded modem connected, open Radio, read the catalog, choose
the actual FT-817 or IC-9100 setup offered by that firmware, and apply while idle.
Watch both the saved setup and binding status. If the result is unknown, refresh
before deciding to apply again. Never infer the model solely from the audio or
serial adapter. Protocol fields and bounds are defined in the
[ALE1 reference](ale1-wire.md); tests use hardware doubles and do not qualify the
operator's actual wiring or radio.

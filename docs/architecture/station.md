<!--
Copyright (C) 2026 Paul R. Decker
SPDX-License-Identifier: GPL-3.0-or-later
-->

# Station session coordination

## Purpose and scope

The operator worker owns one `StationSession`. It creates the selected local or
embedded station provider, owns the host adapters and settings store lent to the
local provider, and retires the provider before replacement or destruction.
`StationRuntime` remains the single adapter for commands, results, events and
station snapshots for both backends. `modem_panel_projection` converts copied
provider state into the Modem tab's presentation without calling the provider.

The worker serializes station operations. The session adds no thread, polling loop or USB traffic.
History, local reception logs and HFLINK reporting stay on the PC.

## Ownership and execution

`WorkerRuntime` owns registry, replay, Audio, receive route, recording, Radio,
then `StationSession`. The session owns copied configuration, a settings store,
a session identity, host adapters and the runtime, in that dependency order.
The borrowed registry, Radio, Audio and route outlive the session. Destruction
therefore releases the runtime before its host adapters and store.

The runtime's address stays stable through `switch_backend`; its existing
`rebind` operation changes the provider. Controller-side UI admission, copied
preferences, settings reconciliation and snapshot publication remain in the
controller. They are not moved into a generic service locator or callback layer.
Commands/results/events continue through the existing `StationRuntime` API.

Startup still sets the remote flag, settles the station, applies eligible local
preferences and starts PC reception services before entering the existing loop.
A failed local settings load is distinct from an absent record. The runtime shows
that failure from the provider's persistence state. With no valid record, the
controller starts recovery with TX permission and automatic answer off; it leaves
the damaged file untouched until the operator applies replacement settings. A new
station still uses the established TX-on default, and a valid record restores its
saved preferences. An explicit Enable TX or answer selection can change the
recovery choices.

A refused TX-permission submission sets the runtime's visible transmit fault,
including when an embedded modem is disconnected or its admission queue refuses
the request. Queuing work on the PC does not confirm that the modem applied it.
The operator must reconnect if needed and request the change again; there is no
automatic retry or extra serial polling.

Switching still requires the controller's idle/connection checks; it retires the
old provider before creating the other. An embedded provider receives no PC
Audio/Radio service bundle. Missing modules leave the runtime unavailable.

Shutdown still uses the existing checked-close loop: up to 400 attempts, stepping
between attempts and sleeping 5 ms. These are existing attempt and sleep bounds,
not a hard real-time wall-clock guarantee. If close cannot be confirmed, the
controller retains the whole worker, including all borrowed dependencies, for
process lifetime. The retained graph prevents dangling provider dependencies.

In plain language: the controller still decides when to do work. The session
keeps the station and everything it borrows alive, and makes sure the old station
has finished before another takes its place.

## Internal API and usage

All APIs below are internal to the desktop application and Qt-free, not new
plugin ABI or wire APIs. StationSession and runtime operations are worker-only.
The pure projection and phase-mapping helpers can run on any caller with coherent
owned/copied inputs; modem_snapshot() also projects under the controller mutex.

| API | Parameters and result | Usage and lifetime |
| --- | --- | --- |
| `StationSession(registry, radio, audio, route, config)` | Borrows the four host services; copies/moves `StationSessionConfig` paths and initial backend choice. Creates the selected provider, or an unavailable runtime when it cannot load. | Construct after borrowed services. Empty settings paths preserve the existing no-store behavior. No port is connected implicitly. |
| `runtime()` | Returns `StationRuntime&`. | Use the existing command/result/event/snapshot API; reference remains valid across backend switches and until session destruction. No extra stepping occurs in this accessor. |
| `receive()` | Returns `PcStationReceive&`. | Existing worker acknowledges local receive requests through this borrowed adapter. Never hand it to the remote modem. |
| `store()` | Returns nullable `PcStationSettingsStore*`. | Existing settings reconciliation uses its asynchronous job slot. Null means no configured PC store, not permission to invent persistence. |
| `retire()` | Returns true only after checked close succeeds; false after the existing retry bound. | Call before destruction. On false, retain the entire dependency graph; destroying only the session is unsafe. |
| `switch_backend(to_embedded)` | Selects the configured remote/local module, returns false if checked retirement or rebind fails. | Caller first performs existing idle/connection admission. No provider is started when retirement fails. A successful switch can still produce an unavailable runtime if the selected module cannot load, as before. |
| `make_modem_panel(remote, saved, embedded, offered, detail, receive_fault)` | Returns a copied `ModemPanelSnapshot`. `remote` may be absent; other inputs are PC preferences, availability and diagnostics. | Pure presentation; no I/O or station mutations. Caller supplies settings reconciliation and revision after projection. |
| `modem_panel_key(panel)` | Returns the existing display-change key. | Used by the controller to avoid unchanged publications. Settings errors retain their separate publication path from preference storage. |
| `panel_phase(ScanPhase/LinkPhase/MessagePhase)` | Each overload returns its named presentation phase. Invalid numeric input maps to scan/link faulted or message failed. | Snapshot conversion only. Exhaustive switches have no default, so new domain enumerators require explicit review. No enum-order coupling. |

Example (following the existing encompassing worker ownership):

```cpp
// worker owns registry, Audio, Radio, route and station_session, in that order.
auto& session = worker->station_session;
auto& runtime = session.runtime();
runtime.step(); // At the existing worker's scheduled station turn only.
const auto snapshot = runtime.snapshot();
// Later, after the existing worker shutdown has retired its receive route:
if (!session.retire())
{
    static_cast<void>(worker.release()); // Retain the entire graph for process lifetime.
}
else
{
    worker.reset();
}
```

This fragment explains ownership, not the complete shutdown sequence. The full
implementation and surrounding PC-service cleanup remain in
`OperatorController::State::run`.

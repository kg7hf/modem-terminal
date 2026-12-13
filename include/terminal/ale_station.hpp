/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

// The ALE station role of a terminal module.
//
// 50K view: one interface stands for a whole ALE station: its settings, its
// commands, its state and what it hears. The ALE page talks to this role and
// is written without regard to where the station runs. A local provider runs the station in
// this process with the selected Audio and Radio. A remote provider relays to
// a modem that runs the same station on its own audio and radio.
//
// Detailed view: the seven calls below are the whole role. Every value that
// crosses it is a bounded copy from shared/station/ale_contract.hpp. Nothing
// borrowed outlives the call it was passed to, in either direction: the
// provider copies an admitted request before submit returns, and the caller
// owns every result, snapshot and event it is handed. No call blocks on the
// station, a device or a transport, and none advances station time.
//
// Ownership and threads: the module root owns the provider and releases it.
// The host holds a borrowed pointer through ModuleRegistry, whose single
// control owner makes all seven calls; they are never made concurrently.
// The provider runs the station on its own serialized owner context and
// hands values across to these calls itself. The registry keeps the root
// loaded until lifecycle() reports the provider detached and drained.
//
// This role is not the receive-only AleReceive role and shares no pointer or
// layout with it. It is not serialized: what crosses USB is the ALE1 wire
// format, which a remote provider produces from these values.
//
// 5th-grade view: this is the counter of the radio shop. You hand over a
// written order and keep your copy. The shop tells you later how it went.
// You never walk into the workshop, and it does not matter whether the
// workshop is behind the counter or in another town.

#include "shared/station/ale_contract.hpp"

#include <span>

namespace modem_app::terminal
{

class AleStationProvider
{
public:
    // Who answers and what it can do: identity, capabilities, limits and
    // whether the station can be reached. A copy; safe at any lifecycle phase.
    [[nodiscard]] virtual station::ProviderInfo info() const noexcept = 0;

    // Admits one command without waiting. The view and everything it points
    // to need only live until this returns. Accepted means the provider owns
    // a copy and has reserved the command's results; it is not the station's
    // acceptance and not completion. Any other status means nothing was kept
    // and no result will follow. The caller supplies the correlation and the
    // binding and scope it read from one and the same snapshot. Stale means
    // that binding is no longer the provider's: the station rebooted or the
    // provider reconnected since the snapshot was read. An admitted command
    // that the provider has not yet handed on when its binding ends is
    // answered rejected/stale by the provider itself. One already handed on
    // keeps the wire's reconciliation rules and is never sent again.
    [[nodiscard]] virtual station::SubmitStatus submit(const station::StationRequestView& request) noexcept = 0;

    // Copies results into the caller's storage and consumes exactly those.
    // A mutation yields an accepted result and later one terminal result; a
    // read yields one terminal result. A zero-length span consumes nothing.
    // A lost connection may yield an unknown outcome, never an invented one.
    [[nodiscard]] virtual station::ResultCount poll_results(std::span<station::StationCommandResult> results) noexcept = 0;

    // Copies the station's state when it differs from the revision the caller
    // already holds; zero asks for the first full copy. The revision is the
    // provider's own and is not reused across a new binding, so a value held
    // from before a reboot or reconnect gets a full copy. The caller's snapshot
    // is written for current and stale and left untouched for unchanged and
    // unavailable.
    [[nodiscard]] virtual station::SnapshotCopy copy_snapshot(station::Revision after, station::Snapshot& snapshot) noexcept = 0;

    // Copies events from the reader's own cursor. Reading consumes nothing,
    // so several readers can follow the same station, and a slow reader
    // cannot hold the station up. The batch reports how many events were
    // lost before the first one returned, and reset_required when the cursor
    // belongs to another device or boot. Each event says whether it arrived
    // live or was recovered from history; only live events may be reported
    // automatically. The cursor names device and boot, not the binding, so a
    // reader keeps its place across a new session on the same boot.
    [[nodiscard]] virtual station::EventBatch read_events(station::EventCursor cursor, std::span<station::StationEvent> events) noexcept = 0;

    // Begins the detach; repeating it is harmless. From here ordinary
    // commands are refused. A local provider stops its own station with
    // checked cleanup and keeps its engine and adapters until that is done.
    // A remote provider gives up control and leaves the modem to its
    // configured loss policy; it does not stop a station set to continue.
    // Failed means the provider still holds its resources.
    [[nodiscard]] virtual station::DetachStatus request_detach() noexcept = 0;

    // Where the provider stands, whether it has drained, and what became of
    // the station. A closed transport is not proof that a remote station
    // stopped: the disposition says continuing or unknown in that case.
    [[nodiscard]] virtual station::ProviderLifecycle lifecycle() const noexcept = 0;

protected:
    ~AleStationProvider() = default; // Owned and released by the module root.
};

} // namespace modem_app::terminal

/*
 * Copyright (C) 2026 Paul R. Decker
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "operator_contract.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace modem_app::terminal
{

// ============================================================================
// Received-AMD history: a PURE projection of the host's existing bounded
// activity into copied rows for a view. Stateless - no retention, dedup
// counters, files, devices, network or Qt - and no decoder changes: it only
// reads the typed commands the core already decoded. A row never attributes
// its sender to any selected peer; the identity key is complete, so a GUI
// refresh keeps a stable selection, and reprojecting unchanged activity
// yields identical rows.
// ============================================================================

// One AMD command's complete identity: the observation that carried it and
// the command's own index within that frame.
struct ReceivedMessageKey
{
    SessionStamp session{};
    std::uint64_t sequence{};
    std::size_t command_index{};
    friend bool operator==(const ReceivedMessageKey&, const ReceivedMessageKey&) = default;
};

// A copied row, exactly what the modem reported. Partial or invalid text is
// RETAINED with its flags, never repaired or dropped; an LQA or unknown
// command is never presented as an AMD. The publication UTC appears only
// when the observation carried one (a replay's stays absent, its sample
// offset retained), and the confirmed frequency is only the provided
// metadata - a declared frequency never becomes a confirmed one here.
struct ReceivedMessageRow
{
    ReceivedMessageKey key{};
    AudioSourceKind source_kind{AudioSourceKind::file};
    std::uint64_t sample_index{};
    std::optional<std::int64_t> observed_utc_unix_milliseconds{};
    AleRxUtcBasis utc_basis{AleRxUtcBasis::unspecified};
    std::optional<std::uint64_t> confirmed_frequency_hz{};
    std::string origin{};
    std::string destination{};
    std::string text{};
    bool origin_complete{};
    bool destination_complete{};
    bool group_call{};
    bool command_valid{};
    bool frame_complete{};
};

struct ReceivedMessageHistorySnapshot
{
    // Newest observation first; within one observation the frame's own
    // command order (by index) is preserved. The text is the exact AMD
    // bytes, spaces included, read within the checked fixed array;
    // command_valid is the producer's verbatim judgment, and frame_complete
    // is the producer's observation kind and frame flags, never inferred
    // from a non-empty text or a conclusion.
    std::vector<ReceivedMessageRow> rows{};
    // Honest coverage: a count of OBSERVATIONS (never a claimed AMD message
    // count, and a clamped corrupt command count invents no missed-AMD
    // figure) - the host's own dropped tally plus whatever lies beyond the
    // bounded activity inspected here, added overflow-safe.
    std::uint64_t omitted_observations{};
};

// Inspect the same bounded window as Heard traffic.
inline constexpr std::size_t received_message_history_span = operator_activity_capacity;

// Projects the host's activity (oldest to newest, as published) into the
// snapshot. `omitted_observations` is the host's own tally of activity it
// no longer holds; the projection adds what it leaves uninspected.
[[nodiscard]] ReceivedMessageHistorySnapshot make_received_message_history(std::span<const AleRxObservation> activity,
                                                                           std::uint64_t omitted_observations = 0U);

} // namespace modem_app::terminal
